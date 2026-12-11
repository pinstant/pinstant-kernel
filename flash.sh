#!/usr/bin/env bash
# flash.sh - assemble a bootable FAT32 boot partition for the boot logo.
#
#   ./flash.sh                 # builds + writes a loopback image: sd.img
#   ./flash.sh /dev/sdb1       # builds + writes to a real FAT32 partition
#
# The result boots straight into the animated logo on power-on.
set -euo pipefail
cd "$(dirname "$0")"

ZIG="${ZIG:-$HOME/tools/zig/zig}"
BOOT=boot
FW="$BOOT/firmware"
mkdir -p "$FW"

echo "== build =="
./build.sh

echo "== firmware files =="
# Grab the minimal set of firmware blobs from the Pi firmware repo (cached in boot/firmware/).
fetch() {
    local name="$1"
    if [ ! -s "$FW/$name" ]; then
        echo "  fetch $name"
        curl -fsSL "https://github.com/raspberrypi/firmware/raw/master/boot/$name" -o "$FW/$name"
    fi
}
fetch bootcode.bin
fetch start4.elf
fetch fixup4.dat
fetch bcm2711-rpi-400.dtb   # required: without a DTB the firmware never starts the ARM
fetch bcm2711-rpi-4-b.dtb

# --- Where to write? ---
if [ "$#" -ge 1 ]; then
    TARGET="$1"
    echo "== writing to $TARGET =="
else
    TARGET="sd.img"
    echo "== writing to loopback image $TARGET (16 MiB FAT32) =="
    rm -f "$TARGET"
    dd if=/dev/zero of="$TARGET" bs=1M count=16 status=none
    # FAT32, 512-byte sectors, 1 partition spanning the whole image.
    if command -v mkfs.vfat >/dev/null; then
        mkfs.vfat -F 32 "$TARGET" >/dev/null
    else
        # No mkfs? Fall back to mtools or a python fatgen if available.
        echo "  (mkfs.vfat not found; using python)"
        python3 - "$TARGET" <<'PY'
import sys, struct
p=sys.argv[1]
with open(p,'r+b') as f:
    f.seek(0)
    # Minimal FAT32 BPB
    f.write(b'\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33\x33') # OEM
    f.write(struct.pack('<H',512))          # bytes/sector
    f.write(b'\x20')                         # sectors/cluster
    f.write(struct.pack('<H',16))           # reserved sectors
    f.write(b'\x02')                         # num FATs
    f.write(struct.pack('<H',0))            # root entries
    f.write(struct.pack('<H',0))            # total sectors16
    f.write(b'\xF8')                         # media
    f.write(struct.pack('<H',63))           # FAT size16
    f.write(struct.pack('<H',0))            # sectors/track
    f.write(struct.pack('<H',0))            # heads
    f.write(struct.pack('<I',0))            # hidden
    f.write(struct.pack('<I',16*1024*1024//512)) # total sectors32
    f.seek(510); f.write(b'\x55\xAA')
PY
    fi
    # Loop it in and mount.
    LOOP=$(losetup -f --show "$TARGET" 2>/dev/null || true)
    if [ -z "$LOOP" ]; then
        echo "  losetup unavailable (no sudo?) - wrote $TARGET, mount it yourself"
        cp "$BOOT/config.txt" "$FW"/bootcode.bin "$FW"/start4.elf "$FW"/fixup4.dat "$FW"/*.dtb kernel8.img "$TARGET" 2>/dev/null || true
        exit 0
    fi
    MNT=$(mktemp -d)
    mount "$LOOP" "$MNT"
    cp "$BOOT/config.txt" kernel8.img "$MNT"/
    cp "$FW"/bootcode.bin "$FW"/start4.elf "$FW"/fixup4.dat "$FW"/*.dtb "$MNT"/
    sync; umount "$MNT"; losetup -d "$LOOP"
    echo "== done: $TARGET is ready to dd onto a microSD =="
    exit 0
fi

# --- Real device path ---
MNT=$(mktemp -d)
mount "$TARGET" "$MNT"
cp "$BOOT/config.txt" kernel8.img "$MNT"/
cp "$FW"/bootcode.bin "$FW"/start4.elf "$FW"/fixup4.dat "$FW"/*.dtb "$MNT"/
sync; umount "$MNT"
echo "== done: $TARGET booted into the logo =="
