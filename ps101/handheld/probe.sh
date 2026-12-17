#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tools=$HOME/ps101-build/tools/usr
export PATH="$tools/lib/llvm-14/bin:$tools/bin:/usr/bin:/bin"
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
src="$PWD/../src"
main=${PROBE_MAIN:-handheld/probe.c}
clang --target=arm-none-eabi -mcpu=cortex-a7 -marm -mfloat-abi=soft -mno-unaligned-access \
 -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -Os -nostdlib -I. -Iinclude -I"$src/kernel" \
 -fuse-ld=lld -Wl,--gc-sections,--defsym=base=0x81000000,-T,link.ld \
 session.S board.c lib.c "$src/kernel/draw.c" "$src/font/font.c" "$main" -DSESSION -DLOADER "$@" -o out/profile.elf
llvm-objcopy-14 -O binary out/profile.elf - >out/profile.bin
python3 - <<'PY'
import struct,zlib,pathlib
p=pathlib.Path('out/profile.bin')
b=p.read_bytes()
p.with_suffix('.pin').write_bytes(struct.pack('<8s4I',b'PS101ARM',len(b),zlib.crc32(b),0x81000000,1)+b)
PY
