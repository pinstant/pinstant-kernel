#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tools=$HOME/ps101-build/tools/usr
export PATH="$tools/bin:/usr/bin:/bin"
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
src=${PINSTANT_SRC:-"$PWD/../src"}
work=$HOME/ps101-build/provider-arm
mkdir -p "$work/obj"
cp -ru "$src"/{libc,pgl} "$work/"
sdk="$PWD/../../sdk"
sed -e 's/Pi400 Console OS/Pinstant PS101/' \
    -e '/^const GLubyte \*glGetString/i extern const char *ps101_renderer(void);' \
    -e 's/"pgl on Broadcom V3D 4.2"/ps101_renderer()/' "$src/pgl/pgl.c" >"$work/pgl/pgl.c"
python3 handheld/raster.py "$src/pgl/pgl_soft.c" "$work/pgl/pgl_soft.c"
q=$1/src
gcc=arm-none-eabi-gcc
flags=(-mcpu=cortex-a7 -marm -mfpu=neon-vfpv4 -mfloat-abi=hard -O3 -fno-math-errno -ffreestanding -fno-builtin -fno-stack-protector -ffunction-sections -fdata-sections -fno-strict-aliasing -fwrapv -fcommon -Ihandheld -I. -I"$work/libc/include" -I"$work/pgl/include" -I"$q" -DUSE_PADS=0 -w)
# Quake's on-disk model formats use 32-bit enum fields.
flags=(-I"$src/kernel" "${flags[@]}" -fno-short-enums -DSOFT_ONLY -DLOADER)
objects=()
sources=("$work"/libc/*.c "$work"/pgl/{pgl,pgl_soft}.c)
# The SDK supplies one staged manifest to both architecture compilers.
# This PGL binding uses the fixed-function path on the small display.
flags+=(-I"$sdk/include" -DQUAKE_RENDER_W=320 -DQUAKE_RENDER_H=240 '-DQUAKE_CMDLINE="+map e1m1"')
python3 - "$1" "$work" <<'PY'
import json,sys
from pathlib import Path
stage,work=map(Path,sys.argv[1:])
b=json.loads((stage/'pin.json').read_text())['build']
args=[*b['cflags'],*['-D'+d for d in b['defines'] if d!='PGL_QUAKE_MODERN']]
(work/'flags').write_text('\n'.join(args)+'\n')
(work/'sources').write_text('\n'.join(str(stage/s) for s in b['sources'])+'\n')
PY
mapfile -t defs <"$work/flags"
mapfile -t files <"$work/sources"
flags+=("${defs[@]}")
sources+=("${files[@]}")
for f in "${sources[@]}"; do
    o=$work/obj/$(basename "$f").o
    "$gcc" "${flags[@]}" -idirafter "$sdk/runtime/libc/include" -c "$f" -o "$o"
    objects+=("$o")
done
sed -n '/^\.text/,$p' handheld/start.S >"$work/jump.S"
"$gcc" "${flags[@]}" -nostdlib -Wl,--gc-sections,-e,engine_start,--defsym=base=0x8a000000,-T,handheld/link.ld \
 handheld/engine.c handheld/metrics.c handheld/round.c "$work/jump.S" "${objects[@]}" -lgcc -o "$work/glquake.elf"
mkdir -p "$1/slices/armv7"
arm-none-eabi-objcopy -O binary "$work/glquake.elf" "$1/slices/armv7/GLQUAKE.ARM"
