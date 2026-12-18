#!/bin/bash
# after regen.sh: post-codegen passes, then the build without a profile (out/nx2-tu)
set -e

cd "${MGR_WORK:?set MGR_WORK to the folder holding mgr-tu}/mgr-tu/src"; tail -3 out/fixpoint.log; grep -q "fixpoint$" out/fixpoint.log
export DEVKITPRO=/opt/devkitpro PATH=/opt/devkitpro/tools/bin:$PATH REXSDK_DIR=$PWD/sdk
touch out/default_image.bin
python3 tools/post_codegen.py > out/post.log 2>&1 || { tail -20 out/post.log; exit 2; }
cmake -S app -B out/nx2-tu -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$PWD/switch2/cmake/switch2-devkitA64.cmake -DREXSDK_DIR=$PWD/sdk -DREXGLUE_BUILD_HOST_TOOLS=OFF -DREXGLUE_RECOMP_DEBUG_INFO=line-tables-only > out/configure.log 2>&1 || { tail -30 out/configure.log; exit 3; }
ninja -C out/nx2-tu -j10 sa2 > out/build1.log 2>&1 || { grep -E "error|undefined|FAILED" out/build1.log | head -40; tail -5 out/build1.log; exit 4; }
tail -4 out/build1.log
