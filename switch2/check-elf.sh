#!/bin/bash
# Switch 2 port: the checks every NRO goes through before elf2nro (kaihen-ports README, "Safety"):
#   1. nand-guard.sh: no linked function that writes to the console's NAND or system storage
#   2. no read of cntvct_el0 (kaiHEN ends the process on it: read cntpct_el0, as armGetSystemTick does)
# Run by rexglue_switch_add_nro (sdk/cmake/rexglue_switch.cmake) as the first POST_BUILD step on the Switch 2:
# a failure stops the build before any NRO is written.
#
#   switch2/check-elf.sh <file.elf>
set -euo pipefail
ELF=${1:?usage: $0 <file.elf>}
DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}
NAND_GUARD=${NAND_GUARD:-$HOME/kaihen-ports/tools/nand-guard.sh}

[ -x "$NAND_GUARD" ] || { echo "check-elf: $NAND_GUARD not found (set NAND_GUARD)" >&2; exit 1; }
"$NAND_GUARD" "$ELF"

if "$DEVKITPRO/devkitA64/bin/aarch64-none-elf-objdump" -d "$ELF" | grep -qP '\tmrs\t.*cntvct_el0'; then
    echo "check-elf: cntvct_el0 read in $ELF: kaiHEN kills the process on it" >&2
    exit 1
fi
echo "check-elf: $ELF passed nand-guard and the cntvct_el0 check"
