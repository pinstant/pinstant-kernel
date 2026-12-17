#!/usr/bin/env bash
# x86-64 UEFI application. Build from a Pinstant superproject on Linux.
set -euo pipefail
cd "$(dirname "$0")/../r40/pocket"
root=../../..
kind=uefi
out=$root/native/pocket
pc=../../uefi
efi=${EFI_PREFIX:-/usr}
lib=${EFI_LIB:-$efi/lib}
cc=${CC:-clang}
target=$root/native/uefi/EFI/BOOT
mkdir -p "$out/$kind" "$target"
N=$root/projects/nes-engine
python3 starline.py
opts=(-std=gnu11 -m64 -mno-red-zone -fpic -fshort-wchar -fno-stack-protector
  -ffunction-sections -fvisibility=hidden -ffreestanding -fno-builtin -fno-strict-aliasing -fno-math-errno -fwrapv
  -fno-asynchronous-unwind-tables -O2 -DPIN_PROFILE_UEFI -DPIN_SHELL_NO_INSTALL -DGNU_EFI_USE_MS_ABI
  -I. -I../../src/kernel -I../../src/libc/include -I"$efi/include/efi" -I"$efi/include/efi/x86_64"
  -I"$out" -I"$N/src" -I"$N/vendor/binjnes" -DBINJNES_CLANG -DBINJNES_VEC_EXTENSIONS=1)
src=("$pc"/{firmware,library}.c runtime.c ../../src/libc/{stdlib,string,stdio,math}.c
     ../../src/kernel/{logo,draw}.c ../../src/font/font2.c engine.c
     "$N/src/nes.c" "$N"/vendor/binjnes/{cartdb,common,emulator}.c)
source frontend.sh
if [[ -n ${PIN_CART_KEY:-} ]]; then
  python3 -B "$root/sdk/tools/cartkit.py" public "$B/cart-key.inc"
  opts+=(-DPIN_DASH_CARTS -I"$root/sdk/runtime/cart")
  if [[ ${PIN_RAVEN_AUDIO:-0} == 1 ]]; then opts+=(-DPIN_RAVEN_AUDIO); fi
  src+=(../../cart/shelf.c ../../cart/graphics.c)
fi
source gb.sh
A=$root/sdk/ports/atari2600/src
opts+=(-I"$A")
src+=(a26_player.c "$A/z26_core.c")
rm -f "$B"/app-*.o "$B"/lwip-*.o "$B"/store-*.o "$B"/tls-*.o
objs=()
for file in "${src[@]}"; do
  obj="$B/app-${#objs[@]}.o"
  prefix=()
  extra=()
  case "$file" in
    */z26_core.c) prefix=(-I"$root/sdk/runtime/libc/include"); extra=(-w);;
    gb_player.c|*/gameboy/*) prefix=(-I"$root/sdk/runtime/libc/include"); extra=("${gbflags[@]}");;
  esac
  "$cc" "${prefix[@]}" "${opts[@]}" "${extra[@]}" -c "$file" -o "$obj"
  objs+=("$obj")
done
sed 's/\*(.reloc)/KEEP(*(.reloc))/' "$lib/elf_x86_64_efi.lds" > "$B/boot.lds"
source "$pc/netbuild.sh"
