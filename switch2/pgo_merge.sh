#!/bin/bash
# Switch 2 port (2026-12-15): profile-guided optimisation, step 2 of 3, on Linux (tools/win/pgo_merge.ps1's job).
# Step 1: the instrumented NRO (cmake -DMGR_PGO=generate, out/nx2-pgo-gen), played on the console, writes
# pgo/sa2_pgo_<N>.stream next to the NRO on the SD card (one per session, app/src/sa2_pgo.cpp). Copy that folder to
# the PC and run this: every session's counts are added into the .gcda files of the profile folder (gcov-tool
# merge-stream), then their summary is filled in (tools/pgo_summary.py: the stream API writes it as zero).
# Step 3: the build with -DMGR_PGO=use.
#
#   switch2/pgo_merge.sh <folder with the .stream files> [profile folder, default pgo/]
#
# The streams name their .gcda files with the profile folder of the instrumented build (MGR_PGO_DIR, absolute) and the
# object's path in the build folder with # for each separator (-fprofile-prefix-path). merge-stream ADDS to .gcda
# files already there: it stops when the profile folder already holds some (move them aside first).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
STREAMS=${1:?usage: switch2/pgo_merge.sh <folder with the .stream files> [profile folder]}
OUT=${2:-$ROOT/pgo}
TOOL=${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin/aarch64-none-elf-gcov-tool
[ -x "$TOOL" ] || { echo "gcov-tool not found: $TOOL" >&2; exit 1; }
shopt -s nullglob
FILES=("$STREAMS"/sa2_pgo_*.stream)
[ ${#FILES[@]} -gt 0 ] || { echo "no sa2_pgo_*.stream in $STREAMS" >&2; exit 1; }
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
EXISTING=("$OUT"/*.gcda)
[ ${#EXISTING[@]} -eq 0 ] || { echo "$OUT already has .gcda files: move them aside first" >&2; exit 1; }
for f in "${FILES[@]}"; do
    echo "merging $(basename "$f") ($(du -h "$f" | cut -f1))"
    "$TOOL" merge-stream "$f"
done
GCDA=("$OUT"/*.gcda)
[ ${#GCDA[@]} -gt 0 ] || { echo "no .gcda in $OUT after merging: the streams name another folder" >&2; exit 1; }
python3 -I "$ROOT/tools/pgo_summary.py" "$OUT" "${#FILES[@]}"
echo "${#FILES[@]} session(s) merged into ${#GCDA[@]} file(s) in $OUT"
