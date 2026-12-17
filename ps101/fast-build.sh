#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
src="$PWD/../src"
tools="$HOME/ps101-build/tools/usr"
export PATH="$tools/lib/llvm-14/bin:$tools/bin:/usr/bin:/bin"
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
python3 -B - <<'PY'
from pathlib import Path
from update import validate
raw=Path("out/quake.bin").read_bytes()
image=Path("out/quake.pin").read_bytes()
crc=validate(image)
assert raw==image[24:]
Path("out/fast.h").write_text(f'#define CORE_CRC 0x{crc:08X}\n#define CORE_BYTES {len(raw)}\n#define CORE_NAME "{crc:08X}.KRN"\n')
PY
clang --target=arm-none-eabi -mcpu=cortex-a7 -marm -mfloat-abi=soft -mno-unaligned-access \
  -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -Os -nostdlib \
  -Iinclude -I. -Iout/fat -I"$src/kernel" -include out/fast.h -fuse-ld=lld -Wl,--gc-sections,--defsym=base=0x81000000,-T,link.ld \
  fast-start.S fast-boot.c board.c lib.c "$src/kernel/draw.c" "$src/font/font.c" sd.c slot.c softsd.c fastsd.c \
  out/fat/ff.c -DLOADER -DSOFT_ONLY -DFAST_SD -o out/fast.elf
llvm-objcopy-14 -O binary out/fast.elf - >out/fast.bin
python3 -B - <<'PY'
from pathlib import Path
import zlib
from update import HEADER,validate,MAGIC
raw=Path('out/fast.bin').read_bytes()
assert len(raw)<32768 and raw[48:52]==b'PFS1'
boot=HEADER.pack(MAGIC,len(raw),zlib.crc32(raw),0x84000000,1)+raw
print(f'Starter {len(boot)} bytes CRC {validate(boot):08X}')
Path('out/fast.pin').write_bytes(boot)
PY
