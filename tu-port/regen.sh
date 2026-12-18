#!/bin/bash
# base codegen -> hidden functions -> post-codegen passes
cd "${MGR_WORK:?set MGR_WORK to the folder holding mgr-tu}/mgr-tu/src"; export REX_MAX_JUMP_TABLE_ENTRIES=1024
R=$PWD/sdk/out/linux-amd64/Release/rexglue
(cd app && REXGLUE_DUMP_IMAGE=$PWD/../out/default_image.bin $R --force codegen sa2_manifest.toml) > out/codegen.log 2>&1 || { tail -20 out/codegen.log; exit 1; }
REXGLUE=$R python3 tools/pointer_fixpoint.py > out/fixpoint.log 2>&1; echo fixpoint $?; cat out/fixpoint.log
