#!/bin/bash
set -eu
cd "$(dirname "$0")"
root=../../..
out=$root/native/pocket
z=$root/.tool/ziglang/zig
kind=${1:-probe}
base=0x40608000
opts=(-target arm-freestanding-eabi -mcpu=cortex_a7 -marm -mfloat-abi=soft -mfpu=none -fno-vectorize -fno-slp-vectorize -ffreestanding -fno-stack-protector -fno-pic -fno-builtin -fno-strict-aliasing -fno-math-errno -ffunction-sections -fdata-sections -O2 -I../../src/kernel -I../../src/libc/include -I.)
src=(boot.S board.c ../../src/kernel/{logo,draw}.c ../../src/font/font2.c)
if [[ $kind = probe ]];then opts+=(-DPROBE); else source full.sh; fi
mkdir -p "$out/$kind"
objs=()
for file in "${src[@]}"; do
 o="$out/$kind/$(basename "$file").o"
 extra=(-marm)
 case "$file" in boot.S|board.c|platform.c|*/draw.c|*/logo.c|*/font2.c) ;; *) extra+=(-mfpu=neon-vfpv4 -mfloat-abi=softfp -O3 -fvectorize -fslp-vectorize);; esac
 case "$file" in */core.c|*/nes.c|engine.c|*/cartdb.c|*/common.c) extra+=(-include "$out/$kind/arm_vec.h");; esac
 prefix=(-I.)
 case "$file" in */z26_core.c) prefix=(-I$root/sdk/runtime/libc/include); extra+=(-fwrapv -w);; esac
 case "$file" in gb_player.c|*/gameboy/*) prefix=(-I$root/sdk/runtime/libc/include); extra+=("${gbflags[@]}");; esac
 "$z" cc "${prefix[@]}" "${opts[@]}" "${extra[@]}" -c "$file" -o "$o"
 objs+=("$o")
done
ld=(-T link.ld --defsym=base=$base --gc-sections "${objs[@]}")
"$z" ld.lld "${ld[@]}" -o "$out/$kind.elf"
"$z" ld.lld "${ld[@]}" --oformat=binary -o "$out/$kind.bin"
if [[ ${2:-} != --binary-only ]]; then python3 image.py "$kind"; fi
