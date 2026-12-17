#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../../.."
root=$PWD
mkdir -p out/pi-cart/check
PYTHONPATH=sdk/tools:sdk/samples python3 -B - <<'PY'
from pathlib import Path
from cart_art import sheet
from pcart import package
for name in ('dusk-run','starfall','tidepool'):
    package(Path('sdk/samples')/name/'game.c',sheet() if name=='dusk-run' else sheet(True)[:448],
            Path('out/pi-cart/check')/(name+'.pcart'),universal=True)
PY
cd out/pi-cart/check
for name in dusk-run starfall tidepool; do
    pad=$(python3 -c 'import sys; b=open(sys.argv[1],"rb").read(); print((int.from_bytes(b[-4:],"little")+16-48-len(b))%4096)' "$name.pcart")
    flags=(-O2 -fno-strict-aliasing "-DCART_FILE=\"$name.pcart\"" -I"$root/sdk/runtime/cart" "$root/kernel/cart/check.c")
    clang "${flags[@]}" -o check-x64
    flags+=(-ffreestanding -nostdlib -fuse-ld=lld)
    clang --target=armv7a-none-eabi -marm -mfpu=neon-vfpv4 -mfloat-abi=hard "${flags[@]}" -o check-arm
    clang --target=aarch64-none-elf "-DCART_PAD=\"$pad\"" "${flags[@]}" -o check-a64
    ./check-x64 >pc.hash
    qemu-arm -cpu cortex-a7 ./check-arm >arm.hash
    qemu-aarch64 ./check-a64 >a64.hash
    test "$(wc -c <pc.hash)" = 8
    cmp arm.hash pc.hash
    cmp a64.hash pc.hash
    echo "PASS $name 125 frames on x86-64, ARM32 and AArch64"
done
