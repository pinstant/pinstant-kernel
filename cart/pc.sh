#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
out="$root/out/cart"
test -f "$out/approved.inc"
cd kernel/r40/pocket
pc=../../uefi
efi=${EFI_PREFIX:-/usr}
lib=${EFI_LIB:-$efi/lib}
cc=clang
B="$out/pc"
target="$out/efi/EFI/BOOT"
mkdir -p "$B" "$target"
opts=(-std=gnu11 -m64 -mno-red-zone -fpic -fshort-wchar -fno-stack-protector
  -ffunction-sections -fvisibility=hidden -ffreestanding -fno-builtin -fno-strict-aliasing
  -fno-asynchronous-unwind-tables -O2 -DPIN_PROFILE_UEFI -DGNU_EFI_USE_MS_ABI -DPIN_CART_TRIAL
  -I. -I../../src/kernel -I../../src/libc/include -I"$efi/include/efi" -I"$efi/include/efi/x86_64"
  -DPIN_LIBRARY -I"$root/sdk/runtime/cart" -I"$out")
for file in ../../cart/pc.c ../../src/libc/{stdlib,string,stdio}.c;do
    "$cc" "${opts[@]}" -Wa,-I,"$out" -c "$file" -o "$B/app-$(basename "$file").o"
done
sed 's/\*(.reloc)/KEEP(*(.reloc))/' "$lib/elf_x86_64_efi.lds" > "$B/boot.lds"
source "$pc/netbuild.sh"
python3 - "$out" <<'PY'
from pathlib import Path
import sys
out=Path(sys.argv[1])
efi=(out/'efi/EFI/PINSTANT/BASE.EFI').read_bytes()
for name in ['dusk','star']:
    assert (out/(name+'.pcart')).read_bytes() not in efi
assert b'PINSTANT-PC64-APPLICATION-v1\0' in efi
PY
