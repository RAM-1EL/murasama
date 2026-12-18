#!/bin/bash
# Switch 2 port of mgr-nx-deko: everything a fresh checkout needs before switch2/build.sh, on Linux (WSL).
#
#   GAME_DIR=/path/to/your/extracted/game switch2/setup.sh
#
# GAME_DIR is your own copy of Metal Gear Rising: Revengeance (Xbox 360, USA/Europe, title 4B4E080A, no title
# update): the folder with default.xex and media/. Nothing derived from it is ever committed.
#   1. sdk/thirdparty from ReXGlue SDK v0.10.0 (tools/fetch_thirdparty.py), plus FFmpeg's config.h Switch branch
#      (the hunk of patches/ffmpeg-0604b46.patch: the fork's config.h is not in its repository)
#   2. the code generator (sdk/out/linux-amd64/Release/rexglue), then the codegen from your default.xex and the
#      optimised post-codegen passes (tools/post_codegen.py): app/generated, about 15 minutes
#   3. the game shader cache (switch2/host_shaders.sh)
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
: "${GAME_DIR:?set GAME_DIR to your extracted game folder (default.xex and media/)}"
CC=${CC:-$(command -v clang || command -v clang-20)}
CXX=${CXX:-$(command -v clang++ || command -v clang++-20)}

mkdir -p assets out
ln -sfn "$GAME_DIR" assets/game_root

[ -d sdk/thirdparty/fmt ] || python3 -I tools/fetch_thirdparty.py
if ! grep -q '__SWITCH__' sdk/thirdparty/FFmpeg/config.h; then
    sed -n 1,13p patches/ffmpeg-0604b46.patch > out/ffmpeg-config.patch
    git apply --directory=sdk/thirdparty/FFmpeg out/ffmpeg-config.patch
fi

if [ ! -x sdk/out/linux-amd64/Release/rexglue ]; then
    (cd sdk && cmake --preset linux-amd64 -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX")
fi
(cd sdk && cmake --build --preset linux-amd64-release --target rexglue)

(cd app && REX_MAX_JUMP_TABLE_ENTRIES=1024 REXGLUE_DUMP_IMAGE="$ROOT/out/default_image.bin" \
    ../sdk/out/linux-amd64/Release/rexglue codegen sa2_manifest.toml > ../out/codegen.log 2>&1)
REXSDK_DIR="$ROOT/sdk" python3 tools/post_codegen.py

switch2/host_shaders.sh "$GAME_DIR"
