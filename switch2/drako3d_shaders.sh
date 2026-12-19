#!/bin/bash
# Switch 2, drako3d build (-DMGR_DRAKO3D=ON): the PC tools and the game shaders' GLSL package it embeds, on Linux (WSL).
# Run after switch2/setup.sh (its host_shaders.sh step extracts the shader containers from your own data000.cpk and
# builds XenosRecomp):
#
#   switch2/drako3d_shaders.sh          the tools, then the package (an NRO with the game shaders built in)
#   switch2/drako3d_shaders.sh --tools  steps 1 and 2 only: what the release build (-DMGR_SD_SHADERS=ON) needs
#
# Steps:
#   1. SPIRV-Cross (a PC tool) built into out/deko3d_tools/spirv-cross-build
#   2. switch2/shaderkit/build.sh switch2: glslang + SPIRV-Tools for the console (uam2rt's GLSL front end)
#   3. XenosRecomp once more with BANJO_DEKO3D_SPIRV_DIR, with the same early-alpha HLSL as the SPIR-V cache
#      -> out/mgr-deko-shaders/spirv (one .spv per shader)
#   4. tools/deko3d_shaders.py --no-uam (SPIR-V -> uam GLSL), tools/deko3d_glsl_opt.py, tools/deko3d_shader_package.py
#      -> app/out/renut_switch/deko3d_glsl.bin + deko3d_glsl_switch.cpp
# The console compiles that GLSL to DKSH with uam2rt on first use. Everything written here is game data: an NRO built
# with it is for your own use only. The release build (-DMGR_SD_SHADERS=ON) needs no package: the console makes it.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
CXX=${CXX:-$(command -v clang++ || command -v clang++-20)}
CC=${CC:-$(command -v clang || command -v clang-20)}
JOBS=${JOBS:-$(nproc)}

CONTAINERS=out/mgr-deko-shaders/containers
RECOMP=out/xenos_recomp/XenosRecomp/XenosRecomp
EA=app/out/pc-me/renut_gpu/early_alpha_hlsl
TOOLS_ONLY=0
[ "${1:-}" = "--tools" ] && TOOLS_ONLY=1
if [ $TOOLS_ONLY = 0 ]; then
    for need in "$CONTAINERS" "$RECOMP" "$EA"; do
        [ -e "$need" ] || { echo "no $need: run switch2/setup.sh (host_shaders.sh) first" >&2; exit 1; }
    done
    command -v zstd >/dev/null || { echo "zstd is needed (apt install zstd)" >&2; exit 1; }
fi

TOOLS=out/deko3d_tools
if [ ! -x "$TOOLS/spirv-cross-build/spirv-cross" ]; then
    [ -d "$TOOLS/spirv-cross-src" ] || git clone -q https://github.com/KhronosGroup/SPIRV-Cross.git "$TOOLS/spirv-cross-src"
    git -C "$TOOLS/spirv-cross-src" checkout -q 41c2648c7d1d45b9c97922af2f6ad75e26802c29
    cmake -S "$TOOLS/spirv-cross-src" -B "$TOOLS/spirv-cross-build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX" -DSPIRV_CROSS_ENABLE_TESTS=OFF \
        -DSPIRV_CROSS_SHARED=OFF -DSPIRV_CROSS_ENABLE_C_API=OFF
    ninja -C "$TOOLS/spirv-cross-build" spirv-cross
fi
[ -f out/shaderkit-switch2/prefix/lib/libglslang.a ] || { switch2/shaderkit/build.sh fetch && switch2/shaderkit/build.sh switch2; }
[ $TOOLS_ONLY = 1 ] && { switch2/shaderkit/build.sh fetch; echo "drako3d tools ready"; exit 0; }

SPV=out/mgr-deko-shaders/spirv
rm -rf "$SPV" out/mgr-deko-shaders/renut_gpu
mkdir -p "$SPV" out/mgr-deko-shaders/renut_gpu
BANJO_DEKO3D_SPIRV_DIR="$ROOT/$SPV" BANJO_HLSL_OVERRIDE="$ROOT/$EA" "$RECOMP" "$CONTAINERS" \
    out/mgr-deko-shaders/renut_gpu/shader_cache.cpp app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common.h \
    > out/mgr-deko-shaders/xenos.log

export DEKO3D_SPIRV_CROSS="$ROOT/$TOOLS/spirv-cross-build/spirv-cross" DEKO3D_ZSTD=$(command -v zstd)
rm -rf out/deko3d_shaders
python3 -I tools/deko3d_shaders.py --spirv "$SPV" --out out/deko3d_shaders --no-uam --jobs "$JOBS" | tail -3
python3 -I tools/deko3d_glsl_opt.py --in out/deko3d_shaders/glsl --out out/deko3d_shaders/glsl_opt --jobs "$JOBS" | tail -1
python3 -I tools/deko3d_shader_package.py
ls -la app/out/renut_switch/
