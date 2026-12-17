#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
python3 -B sdk/samples/dusk-run/pack.py out/cart
python3 -B sdk/samples/starfall/pack.py out/cart
PYTHONPATH=sdk/tools:sdk/samples python3 -B - <<'PY'
from pathlib import Path
from cart_art import sheet
from pcart import package
package(Path('sdk/samples/tidepool/game.c'),sheet(True)[:448],Path('out/cart/tidepool.pcart'))
PY
cd out/cart
for name in dusk star tidepool;do
  flags=(-O2 -fno-strict-aliasing "-DCART_FILE=\"$name.pcart\"" -I"$root/sdk/runtime/cart" "$root/kernel/cart/check.c")
  clang "${flags[@]}" -o check-x64
  clang --target=armv7a-none-eabi -marm -mfpu=neon-vfpv4 -mfloat-abi=hard -ffreestanding \
    -nostdlib -fuse-ld=lld "${flags[@]}" -o check-arm
  ./check-x64 >"$name.pc.hash"
  qemu-arm -cpu cortex-a7 ./check-arm >"$name.arm.hash"
  cmp "$name.arm.hash" "$name.pc.hash"
  test "$(wc -c <"$name.pc.hash")" = 8
  for scene in play title;do cp "$scene.ppm" "$name-$scene.ppm"; done
  echo "PASS $name 125 frames on x86-64 and ARM32"
done
python3 - <<'PY'
from pathlib import Path
import hashlib,struct
lines=[]
for name in ['dusk','star']:
    data=Path(name+'.pcart').read_bytes()
    digest=hashlib.sha256(data).digest()
    frame=struct.unpack('<II',Path(name+'.pc.hash').read_bytes())[0]
    lines.append('{%d,0x%08xu,{%s}},'%(len(data),frame,','.join(map(str,digest))))
Path('approved.inc').write_text('\n'.join(lines)+'\n')
Path('letters.inc').write_text(','.join(map(str,Path('star.pcart').read_bytes()[32:32+448]))+'\n')
PY
