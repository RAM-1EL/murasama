#!/bin/bash
# shaderkit's libraries and the host test tool.
#
#   switch2/shaderkit/build.sh fetch    glslang 15.1.0 with the SPIRV-Tools and SPIRV-Headers commits of its
#                                       known_good.json (the versions validated on the console), in out/shaderkit-src
#   switch2/shaderkit/build.sh host     the libraries for the PC and out/shaderkit-host/shaderkit_host
#   switch2/shaderkit/build.sh switch2  the libraries for the console, in out/shaderkit-switch2/prefix
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SRC=$ROOT/out/shaderkit-src/glslang
XR=$ROOT/app/thirdparty/reblue-XenosRecomp
JOBS=${JOBS:-7}

fetch() {
    mkdir -p "$ROOT/out/shaderkit-src"
    [ -d "$SRC" ] || git clone -q --depth 1 --branch 15.1.0 https://github.com/KhronosGroup/glslang.git "$SRC"
    clone() {  # repo commit dir
        [ -d "$3/.git" ] && return
        mkdir -p "$3"
        (cd "$3" && git init -q && git remote add origin "https://github.com/KhronosGroup/$1.git" &&
         git fetch -q --depth 1 origin "$2" && git checkout -q FETCH_HEAD)
    }
    clone SPIRV-Tools 4d2f0b40bfe290dea6c6904dafdf7fd8328ba346 "$SRC/External/spirv-tools"
    clone SPIRV-Headers 3f17b2af6784bfa2c5aa5dbb8e0e74a607dd8b3b "$SRC/External/spirv-tools/external/spirv-headers"
}

libs() {  # build dir, extra cmake arguments...
    local B=$1; shift
    cmake -S "$SRC" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$B/prefix" \
        -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=ON -DENABLE_HLSL=ON -DGLSLANG_TESTS=OFF -DGLSLANG_ENABLE_INSTALL=ON \
        -DENABLE_GLSLANG_BINARIES=OFF -DENABLE_SPVREMAPPER=OFF -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
        -DSPIRV_WERROR=OFF -DENABLE_CTEST=OFF "$@" > "$B.cmake.log" 2>&1 || { tail -20 "$B.cmake.log"; exit 1; }
    ninja -C "$B" -j"$JOBS" install > "$B.build.log" 2>&1 || { grep -m20 -E "error|Error" "$B.build.log"; exit 1; }
}

host() {
    local B=$ROOT/out/shaderkit-host
    mkdir -p "$B"
    [ -f "$B/libs/prefix/lib/libglslang.a" ] || CC= CXX= CFLAGS= CXXFLAGS= LDFLAGS= libs "$B/libs" -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
    local P=$B/libs/prefix
    local OBJ=$B/obj
    mkdir -p "$OBJ"
    local CXXFLAGS=(-O2 -std=c++20 -fms-extensions -DRENUT_RECOMP -DFMT_HEADER_ONLY -I"$ROOT/switch2/shaderkit/stub"
        -I"$XR/XenosRecomp" -I"$XR/thirdparty/smol-v/source" -I"$XR/thirdparty/xxHash" -I"$XR/thirdparty/zstd/lib"
        -I"$ROOT/sdk/thirdparty/fmt/include" -I"$ROOT/app/src/renut_engine" -I"$P/include")
    python3 -I "$ROOT/switch2/shaderkit/gcc_unions.py" "$XR/XenosRecomp/shader_recompiler.cpp" "$OBJ/shader_recompiler.cpp"
    g++ "${CXXFLAGS[@]}" -fno-strict-aliasing -w -include "$XR/XenosRecomp/pch.h" -c "$OBJ/shader_recompiler.cpp" \
        -o "$OBJ/recomp.o"
    g++ "${CXXFLAGS[@]}" -c "$XR/thirdparty/smol-v/source/smolv.cpp" -o "$OBJ/smolv.o"
    g++ "${CXXFLAGS[@]}" -Wall -include "$XR/XenosRecomp/pch.h" -c "$ROOT/switch2/shaderkit/shaderkit.cpp" -o "$OBJ/shaderkit.o"
    python3 -I "$ROOT/switch2/shaderkit/embed_common.py" "$XR/XenosRecomp/shader_common.h" "$OBJ/shaderkit_common.cpp"
    g++ "${CXXFLAGS[@]}" -I"$ROOT/switch2/shaderkit" -c "$OBJ/shaderkit_common.cpp" -o "$OBJ/common.o"
    g++ "${CXXFLAGS[@]}" -Wall -c "$ROOT/switch2/shaderkit/host_main.cpp" -o "$OBJ/main.o"
    g++ -o "$B/shaderkit_host" "$OBJ"/*.o -L"$P/lib" -lglslang -lglslang-default-resource-limits \
        -lSPIRV-Tools-opt -lSPIRV-Tools /usr/lib/x86_64-linux-gnu/libzstd.so.1 -lpthread
    echo "$B/shaderkit_host"
}

switch2() {
    local B=$ROOT/out/shaderkit-switch2
    local P=$B/prefix
    mkdir -p "$B"
    # The game's toolchain; no timers (getrusage) and no shared libraries; glslang without its OS layer (glslang_os.cpp).
    cmake -S "$SRC" -B "$B/libs" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$ROOT/switch2/cmake/switch2-devkitA64.cmake" \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DENABLE_OPT=ON -DENABLE_HLSL=ON -DGLSLANG_TESTS=OFF \
        -DENABLE_GLSLANG_BINARIES=OFF -DENABLE_SPVREMAPPER=OFF -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
        -DSPIRV_WERROR=OFF -DSPIRV_ALLOW_TIMERS=OFF -DSPIRV_COLOR_TERMINAL=OFF -DENABLE_CTEST=OFF \
        -DGLSLANG_ENABLE_INSTALL=OFF -DSKIP_SPIRV_TOOLS_INSTALL=ON > "$B/cmake.log" 2>&1 || { tail -20 "$B/cmake.log"; exit 1; }
    ninja -C "$B/libs" -j"$JOBS" glslang glslang-default-resource-limits SPIRV-Tools-static SPIRV-Tools-opt \
        > "$B/build.log" 2>&1 || { grep -m20 -E "error|Error" "$B/build.log"; exit 1; }
    rm -rf "$P"
    mkdir -p "$P/lib" "$P/include/glslang/Public" "$P/include/glslang/SPIRV" "$P/include/glslang/Include" \
        "$P/include/glslang/MachineIndependent" "$P/include/spirv-tools"
    cp "$B/libs/glslang/libglslang.a" "$B/libs/glslang/libglslang-default-resource-limits.a" \
        "$B/libs/External/spirv-tools/source/libSPIRV-Tools.a" \
        "$B/libs/External/spirv-tools/source/opt/libSPIRV-Tools-opt.a" "$P/lib/"
    # The headers glslang's install puts in place (its install rules are off here).
    cp "$SRC"/glslang/Public/ShaderLang.h "$SRC"/glslang/Public/ResourceLimits.h \
        "$SRC"/glslang/Public/resource_limits_c.h "$P/include/glslang/Public/"
    cp "$SRC"/glslang/Include/ResourceLimits.h "$SRC"/glslang/Include/glslang_c_interface.h \
        "$SRC"/glslang/Include/glslang_c_shader_types.h "$SRC"/glslang/Include/visibility.h "$P/include/glslang/Include/"
    cp "$SRC"/glslang/MachineIndependent/Versions.h "$P/include/glslang/MachineIndependent/"
    cp "$SRC"/SPIRV/GlslangToSpv.h "$SRC"/SPIRV/Logger.h "$SRC"/SPIRV/SpvTools.h "$SRC"/SPIRV/disassemble.h \
        "$SRC"/SPIRV/spirv.hpp "$P/include/glslang/SPIRV/"
    cp "$B/libs/include/glslang/build_info.h" "$P/include/glslang/"
    cp "$SRC"/External/spirv-tools/include/spirv-tools/libspirv.h "$SRC"/External/spirv-tools/include/spirv-tools/libspirv.hpp \
        "$SRC"/External/spirv-tools/include/spirv-tools/linker.hpp "$SRC"/External/spirv-tools/include/spirv-tools/optimizer.hpp \
        "$P/include/spirv-tools/"
    ls -l "$P/lib"
}

case "${1:-}" in
    fetch) fetch ;;
    host) fetch; host ;;
    switch2) fetch; switch2 ;;
    *) echo "usage: $0 fetch|host|switch2" >&2; exit 1 ;;
esac
