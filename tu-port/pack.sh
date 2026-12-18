#!/bin/bash
# pack.sh <version>: wraps the checked ELF and puts it in the card folder
set -e
cd "${MGR_WORK:?set MGR_WORK to the folder holding mgr-tu}/mgr-tu/src"; V=$1; B=out/nx2-tu; O=${OUT:-$PWD/out/release}; mkdir -p $O
export PATH=/opt/devkitpro/tools/bin:$PATH
strings $B/sa2.stripped.elf | grep -m1 "build $V"
switch2/check-elf.sh $B/sa2 || { echo CHECK FAILED; exit 1; }
# the stripped copy that gets wrapped must be the checked code
for s in .text .rodata .data; do
  for f in sa2 sa2.stripped.elf; do /opt/devkitpro/devkitA64/bin/aarch64-none-elf-objcopy -O binary --only-section=$s $B/$f /tmp/sec.$f; done
  cmp /tmp/sec.sa2 /tmp/sec.sa2.stripped.elf; [ -s /tmp/sec.sa2 ] && echo "$s identical"
done
nacptool --create "Metal Gear Rising DLC (Switch 2)" "MGR-NX, kaiHEN port" "0.2.2-$V" $B/mgr-dlc.nacp
elf2nro $B/sa2.stripped.elf $B/mgr-dlc.nro --nacp=$B/mgr-dlc.nacp --icon=app/icon_mgr.jpg
cp $B/sa2 ../sa2.$V.elf; cp $B/mgr-dlc.nro $O/mgr-dlc.nro; cmp $B/mgr-dlc.nro $O/mgr-dlc.nro; ls -la $O
