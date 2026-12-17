#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tools=$HOME/ps101-build/tools/usr
export PATH="$tools/bin:$HOME/ps101-build/pikit/usr/bin:$PATH"
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
src=${PINSTANT_SRC:-"$PWD/../src"}
work=$HOME/ps101-build/profile-arm
mkdir -p "$work/obj" out/fat
cp -ru "$src"/{libc,pgl} "$work/"
sdk="$PWD/../../sdk"
cp "$src"/fatfs/{ff.c,ff.h,ff_smp.h,diskio.h,LICENSE.txt} out/fat/
sed -E 's/^(#define FF_FS_READONLY)[[:space:]]+0/\1 1/;s/^(#define FF_(FS_MINIMIZE|USE_MKFS|USE_EXPAND|USE_CHMOD|USE_LABEL|USE_LFN|MULTI_PARTITION|LBA64|FS_EXFAT|VOLUMES))[[:space:]]+[0-9]+/\1 0/;s/^#define FF_VOLUMES 0/#define FF_VOLUMES 1/;s/^#define FF_FS_MINIMIZE 0/#define FF_FS_MINIMIZE 3/' "$src/fatfs/ffconf.h" >out/fat/ffconf.h
sed -e 's/Pi400 Console OS/Pinstant PS101/' \
    -e '/^const GLubyte \*glGetString/i extern const char *ps101_renderer(void);' \
    -e 's/"pgl on Broadcom V3D 4.2"/ps101_renderer()/' "$src/pgl/pgl.c" >"$work/pgl/pgl.c"
python3 handheld/raster.py "$src/pgl/pgl_soft.c" "$work/pgl/pgl_soft.c"
gcc=arm-none-eabi-gcc
flags=(-mcpu=cortex-a7 -marm -mfpu=neon-vfpv4 -mfloat-abi=hard -O3 -fno-math-errno -ffreestanding -fno-builtin -fno-stack-protector -ffunction-sections -fdata-sections -fno-strict-aliasing -fwrapv -fcommon -Ihandheld -I. -I"$work/libc/include" -I"$work/pgl/include" -w)
# Quake's on-disk model formats use 32-bit enum fields.
flags=(-I"$src/kernel" "${flags[@]}" -fno-short-enums -Iout/fat -DSOFT_ONLY -DLOADER)
objects=()
sources=("$work"/libc/*.c "$work"/pgl/{pgl,pgl_soft}.c)
flags+=(-I"$sdk/include" -I"$sdk/runtime/cart" -DPIN_PS101_AUDIO)
for f in "${sources[@]}"; do
    o=$work/obj/$(basename "$f").o
    if [[ ! -f $o || $f -nt $o || handheld/build.sh -nt $o || handheld/setjmp.h -nt $o || handheld/services.h -nt $o ]]; then
        "$gcc" "${flags[@]}" -idirafter "$sdk/runtime/libc/include" -c "$f" -o "$o"
    fi
    objects+=("$o")
done
if [[ -n ${PS101_INSTALLED_ENGINE:-} ]]; then
    # A kernel-only update must target the existing verified provider.
    test "$(sha256sum "$PS101_INSTALLED_ENGINE" | cut -d' ' -f1)" = 4e9fd2a6e8f54894f0e6f1d3dd70580951b6d5fbad8701a53ceafcdf3c18b5ee
    cp "$PS101_INSTALLED_ENGINE" out/glquake.arm
else
    python3 -B "$sdk/ports/quake/package_engine.py" --extract-arm out/glquake.arm
fi
python3 - <<'PY'
import pathlib,zlib
b=pathlib.Path('out/glquake.arm').read_bytes()
assert 0<len(b)<4194304
pathlib.Path('out/provider.h').write_text(f'#define ENGINE_SIZE {len(b)}u\n#define ENGINE_CRC {zlib.crc32(b)}u\n')
PY
flags+=(-Iout)
cart_sources=(handheld/audio.c)
fat=out/fat
if [[ -n ${PIN_CART_KEY:-} ]]; then
    python3 -B "$sdk/tools/cartkit.py" public out/cart-key.inc
    fat=out/cartfat
    mkdir -p "$fat"
    cp out/fat/{ff.c,ff.h,ff_smp.h,diskio.h,LICENSE.txt} "$fat/"
    sed -E 's/^#define FF_FS_READONLY[[:space:]]+1/#define FF_FS_READONLY 0/;s/^#define FF_FS_MINIMIZE[[:space:]]+3/#define FF_FS_MINIMIZE 0/;s/^#define FF_FS_NORTC[[:space:]]+0/#define FF_FS_NORTC 1/' out/fat/ffconf.h >"$fat/ffconf.h"
    flags=(-I"$fat" "${flags[@]}" -DPIN_DASH_CARTS -DSD_UPDATE)
    cart_sources+=(handheld/update.c ../cart/shelf.c ../cart/graphics.c)
fi
objects=()
for f in "$work"/libc/*.c "$work"/pgl/pgl.c; do objects+=("$work/obj/$(basename "$f").o"); done
source handheld/dash.sh
cp -ru "$src/net" "$work/"
net=$work/net/lwip/src
flags+=(-I"$work/net" -I"$net/include" -I"$src/lib")
for f in "$net"/core/*.c "$net"/core/ipv4/*.c "$net"/netif/ethernet.c "$src/kernel/wifi_crypto.c"; do
    o=$work/obj/net-$(basename "$f").o
    if [[ ! -f $o || $f -nt $o || handheld/build.sh -nt $o || "$work/net/lwipopts.h" -nt $o ]]; then
        "$gcc" "${flags[@]}" -O2 -c "$f" -o "$o"
    fi
    objects+=("$o")
done
"$gcc" "${flags[@]}" -nostdlib -Wl,--gc-sections,--defsym=base=0x84000000,-T,handheld/link.ld \
 handheld/dashboard.c handheld/mali.c handheld/network.c "$src/lib/sha256.c" "${cart_sources[@]}" \
 handheld/start.S handheld/platform.c handheld/round.c handheld/cpu.c handheld/card.c handheld/input.c "$work/ui/pocket.c" \
 board.c sd.c slot.c softsd.c fastsd.c -DFAST_SD "$fat/ff.c" "$src/kernel/draw.c" "$src/font/font.c" "$src/font/font2.c" \
 "${objects[@]}" -lgcc -o "$work/quake.elf"
# U01 starts with the VFP disabled and the MMU off. Use integer accesses only.
"$gcc" -mcpu=cortex-a7 -marm -mfloat-abi=soft -mno-unaligned-access -Os -I. -Iinclude -I"$src/kernel" -fno-builtin -ffunction-sections -fdata-sections -nostdlib -Wl,--gc-sections,--defsym=base=0x81000000,-T,link.ld \
 session.S board.c lib.c handheld/stage.c -lgcc -o "$work/stage.elf"
arm-none-eabi-objcopy -O binary "$work/stage.elf" "$work/stage.bin"
cp "$work/stage.bin" out/
arm-none-eabi-size "$work/quake.elf"
arm-none-eabi-objcopy -O binary "$work/quake.elf" "$work/quake.bin"
cp "$work"/quake.{bin,elf} out/
python3 - <<'PY'
import struct,zlib,pathlib
p=pathlib.Path('out/quake.bin')
raw=p.read_bytes()
print('image size',len(raw),struct.unpack_from('<III',raw,36))
p.with_suffix('.pin').write_bytes(struct.pack('<8s4I',b'PS101ARM',len(raw),zlib.crc32(raw),0x84000000,1)+raw)
PY
bash fast-build.sh
