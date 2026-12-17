#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
cd out/cart
ps="$root/kernel/ps101"
h="$ps/handheld"
clang --target=armv7a-none-eabi -mcpu=cortex-a7 -marm -mfpu=neon-vfpv4 -mfloat-abi=hard \
  -fno-builtin -fno-strict-aliasing -ffreestanding -fno-stack-protector -O2 -DPIN_LIBRARY \
  -ffunction-sections -fdata-sections -nostdlib -fuse-ld=lld \
  -Wl,--gc-sections,--defsym=base=0x84000000,-T,"$h/link.ld" \
  -I. -I"$ps" -I"$ps/include" -I"$h" -I"$root/kernel/src/kernel" -I"$root/sdk/runtime/cart" \
  "$root/kernel/cart/arm.c" "$h/start.S" "$h/cpu.c" "$ps/board.c" "$ps/lib.c" \
  "$root/kernel/src/lib/sha256.c" -o library.elf
arm-none-eabi-objcopy -O binary library.elf library.bin
python3 - <<'PY'
from pathlib import Path
import struct,zlib
data=Path('library.bin').read_bytes()
for name in ['dusk','star']:
    assert Path(name+'.pcart').read_bytes() not in data
Path('library.pin').write_bytes(struct.pack('<8s4I',b'PS101ARM',len(data),zlib.crc32(data),0x84000000,1)+data)
PY
rc=0
timeout 6 qemu-system-arm -machine virt -cpu cortex-a7 -smp 1 -m 2048M -nodefaults -display none \
 -monitor none -serial stdio -nic none -no-reboot \
 -device loader,file=dusk.pcart,force-raw=on,addr=0x88000000 \
 -device loader,file=star.pcart,force-raw=on,addr=0x88100000 \
 -device loader,file=library.bin,force-raw=on,addr=0x84000000,cpu-num=0 >arm.log 2>&1 || rc=$?
cat arm.log
test "$rc" = 124
grep -q 'LIBRARY PASS' arm.log
grep -q 'CART END' arm.log
