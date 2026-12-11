#!/usr/bin/env python3
# seed_games.py - add a games/ dir (with a few small ROMs) to a FAT32 image.
#
# The dashboard lists whatever it finds in the games/ dir on the SD card, so
# this gives the real Pi something to show. It appends a GAMES directory and
# three tiny files (SNAKE.ROM / PONG.ROM / DINO.ROM) to an existing FAT32
# image, reusing free clusters and updating both FAT copies.
#
#   ./seed_games.py sd.img
#
# Works on a full-image FAT32 (partition at LBA 0) or an MBR image (it finds
# the first 0x0C partition). No external deps.

import struct, sys

SECT = 512

def w16(b, o, v): b[o] = v & 0xFF; b[o+1] = (v >> 8) & 0xFF
def w32(b, o, v):
    b[o] = v & 0xFF; b[o+1] = (v >> 8) & 0xFF
    b[o+2] = (v >> 16) & 0xFF; b[o+3] = (v >> 24) & 0xFF
def r16(b, o): return b[o] | (b[o+1] << 8)
def r32(b, o): return b[o] | (b[o+1] << 8) | (b[o+2] << 16) | (b[o+3] << 24)

def dir_entry(b, off, name11, attr, start, size):
    b[off:off+11] = name11
    b[off+11] = attr
    w16(b, off+26, start)   # FAT32: first cluster at +26
    w32(b, off+28, size)

def main(path):
    with open(path, 'rb') as f:
        img = bytearray(f.read())

    # --- find partition start (MBR or full-image) ---
    if img[510] == 0x55 and img[511] == 0xAA:          # MBR present
        p = 0x1BE
        if img[p+4] == 0x0C:
            part_lba = r32(img, p+8)
        else:
            part_lba = 0
    else:
        part_lba = 0
    b = part_lba * SECT                                  # byte offset of BPB

    # --- BPB ---
    spc      = img[b+13]
    reserved = r16(img, b+14)
    nfats    = img[b+16]
    fat_size = r32(img, b+36)
    root_cl  = r32(img, b+44)
    if fat_size == 0:
        print("not a FAT32 image (fat_size==0); skipping", file=sys.stderr)
        return
    data_start = reserved + nfats * fat_size             # relative sector
    data_abs   = part_lba + data_start                   # absolute sector of cluster 2
    clus_off   = lambda c: (data_abs + (c - 2) * spc) * SECT
    fat0_off   = (part_lba + reserved) * SECT
    fat1_off   = (part_lba + reserved + fat_size) * SECT

    # --- find a free cluster (FAT entry == 0) ---
    def free_cluster():
        for c in range(3, 1 << 20):
            if r32(img, fat0_off + c*4) == 0:
                return c
        raise SystemExit("no free cluster")
    def set_fat(c, v):
        w32(img, fat0_off + c*4, v); w32(img, fat1_off + c*4, v)

    # --- find an empty slot in the root dir ---
    root_off = clus_off(root_cl)
    slot = None
    for e in range(16):
        o = root_off + e*32
        if img[o] == 0x00 or img[o] == 0xE5:
            slot = o; break
    if slot is None:
        print("root dir full; skipping", file=sys.stderr)
        return

    # --- allocate clusters: games dir + 3 rom files ---
    gdir   = free_cluster()
    roms   = [(b"SNAKE   ROM", 16), (b"PONG    ROM", 16), (b"DINO    ROM", 16)]
    rom_cl = [free_cluster() for _ in roms]

    # --- write root entry: GAMES (dir) ---
    dir_entry(img, slot, b"GAMES     ", 0x10, gdir, 0)

    # --- write games dir (cluster gdir) ---
    g_off = clus_off(gdir)
    dir_entry(img, g_off + 0*32, b".          ", 0x10, gdir, 0)
    dir_entry(img, g_off + 1*32, b"..         ", 0x10, root_cl, 0)
    for i, (name, size) in enumerate(roms):
        dir_entry(img, g_off + (2+i)*32, name, 0x20, rom_cl[i], size)
        # file data: a few recognizable bytes
        fo = clus_off(rom_cl[i])
        for k in range(size):
            img[fo+k] = (k + i*7) & 0xFF

    # --- mark all clusters as EOF (single-cluster chains) ---
    set_fat(gdir, 0x0FFFFFF8)
    for c in rom_cl:
        set_fat(c, 0x0FFFFFF8)

    with open(path, 'wb') as f:
        f.write(img)
    print(f"seeded {path}: games/ -> SNAKE.ROM PONG.ROM DINO.ROM")

if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(1)
    main(sys.argv[1])
