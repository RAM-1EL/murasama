#!/bin/bash
# Switch 2 port: Renut's game shader cache, built on Linux (WSL) from the player's own media/data000.cpk.
# The Windows chain (tools/win/build_mgr_deko_shaders.ps1 + a PC build) does the same; the Switch 2 build draws with
# plume's Vulkan back end on OunceVK, so it needs the SPIR-V cache only (no deko3d GLSL package).
#
#   switch2/host_shaders.sh [game folder]      (default: assets/game_root)
#
# Steps:
#   1. out/tools/cpk_shader_scan (tools/installer_probe/cpk_shader_scan.cpp; _fseeki64 is Windows-only)
#   2. tools/extract_mgr_cpk_shaders.py -> out/mgr-deko-shaders/containers (1202 containers)
#   3. XenosRecomp (reblue fork, RENUT, no DXIL) built with clang into out/xenos_recomp; DXC from out/dxc-bin
#      (github.com/renderbag/dxc-bin, linked into the submodule path by this script)
#   4. the translator twice around tools/renut_early_alpha.py, as gpu.cmake does -> app/out/pc-me/renut_gpu/shader_cache.cpp
#   5. tools/renut_switch_shader_cache.py -> app/out/renut_switch/shader_cache_switch.cpp + spirv_cache.zst
# Everything written here is game data: never commit or distribute it.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
GAME=${1:-$ROOT/assets/game_root}
cd "$ROOT"
CXX=${CXX:-$(command -v clang++ || command -v clang++-20)}
CC=${CC:-$(command -v clang || command -v clang-20)}

XR=app/thirdparty/reblue-XenosRecomp
if [ ! -x out/dxc-bin/bin/x64/dxc-linux ]; then
    git clone -q --depth 1 https://github.com/renderbag/dxc-bin.git out/dxc-bin
fi
ln -sfn ../../../../../out/dxc-bin/bin "$XR/thirdparty/dxc-bin/bin"
ln -sfn ../../../../../out/dxc-bin/lib "$XR/thirdparty/dxc-bin/lib"

mkdir -p out/tools
[ -x out/tools/cpk_shader_scan ] || "$CXX" -O2 -std=c++17 -D_fseeki64=fseeko \
    tools/installer_probe/cpk_shader_scan.cpp -o out/tools/cpk_shader_scan
CONTAINERS=out/mgr-deko-shaders/containers
[ -d "$CONTAINERS" ] || python3 -I tools/extract_mgr_cpk_shaders.py "$GAME" --out "$CONTAINERS" \
    --scanner out/tools/cpk_shader_scan

if [ ! -f out/xenos_recomp/build.ninja ]; then
    cmake -S "$XR" -B out/xenos_recomp -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER="$CC" \
        -DCMAKE_CXX_COMPILER="$CXX" -DXENOS_RECOMP_RENUT=ON -DXENOS_RECOMP_DXIL=OFF
fi
cmake --build out/xenos_recomp --target XenosRecomp
RECOMP=$ROOT/out/xenos_recomp/XenosRecomp/XenosRecomp

GEN=app/out/pc-me/renut_gpu
COMMON=$XR/XenosRecomp/shader_common.h
EA=$GEN/early_alpha_hlsl
rm -rf "$EA"; mkdir -p "$EA"
BANJO_HLSL_DUMP_ONLY=1 "$RECOMP" "$CONTAINERS" "$GEN/early_alpha_pass1.cpp" "$COMMON" "$EA"
python3 -I tools/renut_early_alpha.py "$EA"
BANJO_HLSL_OVERRIDE="$ROOT/$EA" "$RECOMP" "$CONTAINERS" "$GEN/shader_cache.cpp" "$COMMON"
python3 -I tools/renut_switch_shader_cache.py --pc app/out/pc-me
ls -la app/out/renut_switch/
