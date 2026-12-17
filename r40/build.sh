#!/bin/bash
set -eu
cd "$(dirname "$0")"
z=../../.tool/ziglang/zig
out=../../native
for kind in test standalone; do
 base=0x40608000
 flags=-DTEST_HANDOFF
 if [ "$kind" = standalone ]; then base=0x40008000; flags=-DSTANDALONE; fi
 objs=""
 for file in entry.S board.c ../src/kernel/logo.c ../src/kernel/draw.c ../src/font/font2.c; do
  o="$out/$kind-$(basename "$file").o"
  "$z" cc -target arm-freestanding-eabi -mcpu=cortex_a7 -marm -mfloat-abi=soft -fno-vectorize -fno-slp-vectorize -ffreestanding -fno-stack-protector -fno-pic -ffunction-sections -fdata-sections -Os -I../src/kernel "$flags" -c "$file" -o "$o"
  objs="$objs $o"
 done
 "$z" ld.lld -T layout.ld --defsym=base=$base --gc-sections -o "$out/$kind.elf" $objs
 "$z" ld.lld -T layout.ld --defsym=base=$base --gc-sections --oformat=binary -o "$out/$kind.bin" $objs
done
