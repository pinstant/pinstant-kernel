#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
src="$PWD/../src"
tools="$HOME/ps101-build/tools/usr"
export PATH="$tools/lib/llvm-14/bin:$tools/bin:/usr/bin:/bin"
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
mkdir -p out/updatefat
cp "$src"/fatfs/{ff.c,ff.h,ff_smp.h,diskio.h,LICENSE.txt} out/updatefat/
# Reuse the profile configuration but enable writes and free space queries.
sed -E 's/^#define FF_FS_READONLY[[:space:]]+1/#define FF_FS_READONLY 0/;s/^#define FF_FS_MINIMIZE[[:space:]]+3/#define FF_FS_MINIMIZE 0/;s/^#define FF_FS_NORTC[[:space:]]+0/#define FF_FS_NORTC 1/' out/fat/ffconf.h >out/updatefat/ffconf.h
clang --target=arm-none-eabi -mcpu=cortex-a7 -marm -mfloat-abi=soft -mno-unaligned-access \
  -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -O3 -nostdlib \
  -Iinclude -I. -Iout/updatefat -I"$src/kernel" -fuse-ld=lld -Wl,--gc-sections,--defsym=base=0x81000000,-T,link.ld \
  session.S board.c lib.c "$src/kernel/draw.c" "$src/font/font.c" sd.c slot.c softsd.c card-install.c \
  out/updatefat/ff.c -DSESSION -DLOADER -DSOFT_ONLY -DSD_UPDATE -o out/card-install.elf
test "$((16#$(llvm-nm-14 out/card-install.elf | awk '$3=="bss_end" { print $1 }')))" -lt $((0x81010000))
llvm-objcopy-14 -O binary out/card-install.elf - >out/card-install.bin
