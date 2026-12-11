#!/usr/bin/env python3
# mkimage.py - build a bootable FAT32 image for the Pi 4 / Pi 400 boot logo.
#
# Writes a 16 MiB image: MBR + one FAT32 partition (1 MiB aligned) holding the
# boot files. No external deps (no mkfs.vfat / mtools needed).
#
#   ./mkimage.py <out.img> <file1> <file2> ...
#
# The Pi's bootcode.bin scans for a FAT partition, so this boots as-is.

import struct, sys, math

def build(out_path, files):
    SECT = 512
    IMG_SECTORS = 16 * 1024 * 1024 // SECT      # 16 MiB
    PART_START = 2048                            # 1 MiB alignment
    PART_SECTORS = IMG_SECTORS - PART_START       # 15 MiB partition

    SPC = 8                                       # sectors per cluster
    RESERVED = 32                                 # reserved sectors (BPB area)
    NFATS = 2
    # FAT size from the standard formula
    fat_size = math.ceil((PART_SECTORS - RESERVED) / (SPC * (SECT // 4 - 1) + 4))
    data_start = RESERVED + NFATS * fat_size      # first data cluster sector (rel)
    n_clusters = (PART_SECTORS - data_start) // SPC

    img = bytearray(IMG_SECTORS * SECT)

    # ---- MBR ----
    mbr = bytearray(SECT)
    P = 0x1BE                                     # first partition entry (offset 446)
    mbr[P + 0] = 0x00                             # boot flag
    # CHS start: cyl 0, head 32, sec 33  (LBA 2048 @ 63spt/255h)
    mbr[P + 1] = 0x20
    mbr[P + 2] = 0x21
    mbr[P + 3] = 0x00
    mbr[P + 4] = 0x0C                             # type: FAT32 CHS
    # CHS end: max (255,254,63) — signals "use LBA" for type 0x0C
    mbr[P + 5] = 0xFF
    mbr[P + 6] = 0xFE
    mbr[P + 7] = 0x3F
    struct.pack_into('<I', mbr, P + 8, PART_START)
    struct.pack_into('<I', mbr, P + 12, PART_SECTORS)
    mbr[0x1FE] = 0x55; mbr[0x1FF] = 0xAA
    img[0:SECT] = mbr

    base = PART_START * SECT                       # byte offset of partition start

    # ---- BPB ----
    b = base
    img[b+0:b+3] = b'\xEB\x58\x90'                 # jmp short, nop
    img[b+3:b+11] = b'PIBOOT  '                     # OEM
    struct.pack_into('<H', img, b+11, SECT)         # bytes/sector
    img[b+13] = SPC                                 # sectors/cluster
    struct.pack_into('<H', img, b+14, RESERVED)     # reserved
    img[b+16] = NFATS                               # num FATs
    struct.pack_into('<H', img, b+17, 0)            # root entries (FAT32=0)
    struct.pack_into('<H', img, b+19, 0)            # total sectors 16
    img[b+21] = 0xF8                                # media
    struct.pack_into('<H', img, b+22, 0)            # FAT size 16
    struct.pack_into('<H', img, b+24, 0)            # sectors/track
    struct.pack_into('<H', img, b+26, 0)            # heads
    struct.pack_into('<I', img, b+28, 0)            # hidden
    struct.pack_into('<I', img, b+32, PART_SECTORS) # total sectors 32
    struct.pack_into('<I', img, b+36, fat_size)     # FAT size 32
    struct.pack_into('<H', img, b+40, 0)            # ext flags
    struct.pack_into('<H', img, b+42, 0)            # FS version
    struct.pack_into('<I', img, b+44, 2)            # root cluster
    struct.pack_into('<I', img, b+48, 1)            # FSInfo sector
    struct.pack_into('<I', img, b+52, 6)            # backup boot sector
    img[b+66] = 0x80                                # drive number
    img[b+68] = 0x29                                # boot signature
    struct.pack_into('<I', img, b+69, 0x40040040)   # volume serial
    img[b+73:b+84] = b'PINSTANT   '                  # volume label (11 bytes)
    img[b+84:b+92] = b'FAT32   '                     # FS type
    img[b+510] = 0x55; img[b+511] = 0xAA
    # ---- FSInfo (sector 1) ----
    fi = base + 1 * SECT
    struct.pack_into('<I', img, fi, 0x41615252)     # 'RRAR'
    struct.pack_into('<I', img, fi+484, 0x61417272) # 'rArA'
    struct.pack_into('<I', img, fi+488, fat_size)
    struct.pack_into('<I', img, fi+492, 6)
    struct.pack_into('<I', img, fi+508, 0xAA550000)

    # ---- FAT tables ----
    def fat_off(fat_no):
        return base + (RESERVED + fat_no * fat_size) * SECT
    fat0 = fat_off(0)
    # mark cluster 0,1 reserved; 2 = root (chain to EOF since root dir is 1 cluster)
    for c in (0, 1):
        struct.pack_into('<I', img, fat0 + c*4, 0x0FFFFFF8)
    # root dir = cluster 2, single cluster
    struct.pack_into('<I', img, fat0 + 2*4, 0x0FFFFFF8)
    # (file chains filled below, then mirror to FAT1)

    # ---- allocate file clusters ----
    def cluster_off(c):
        return base + (data_start + (c - 2) * SPC) * SECT
    next_cluster = [3]
    def alloc(n):
        start = next_cluster[0]
        for i in range(n):
            c = start + i
            # next = real cluster number (or EOF if last). Top 4 bits masked by reader.
            v = (start + i + 1) if i < n - 1 else 0x0FFFFFF8
            struct.pack_into('<I', img, fat0 + c*4, v)
        next_cluster[0] = start + n
        return start

    # ---- root directory (cluster 2) ----
    root_off = cluster_off(2)
    def dir_entry(off, name, size, start, mtime=0x5A2D0000):
        img[off:off+11] = name.ljust(11, b' ')
        img[off+11:off+14] = b'   '
        img[off+14] = 0x00                      # attr
        img[off+15] = 0x00                      # NTRES
        struct.pack_into('<H', img, off+18, 0)  # create time
        struct.pack_into('<H', img, off+20, mtime >> 16)  # mod date
        struct.pack_into('<H', img, off+22, mtime & 0xFFFF) # mod time
        struct.pack_into('<H', img, off+24, 0)  # ldir date
        struct.pack_into('<H', img, off+26, start)  # first cluster
        struct.pack_into('<I', img, off+28, size)
    # '.' and '..'
    dir_entry(root_off, b'.', 0, 2)
    dir_entry(root_off + 32, b'..', 0, 2)
    doff = root_off + 64
    for path in files:
        data = open(path, 'rb').read()
        size = len(data)
        ncl = max(1, math.ceil(size / (SPC * SECT)))
        start = alloc(ncl)
        # 8.3 name from basename
        import os
        base_name = os.path.basename(path)
        stem, dot, ext = base_name.partition('.')
        stem8 = stem[:8].upper().ljust(8).encode()
        ext3 = (ext[:3] if dot else b'').upper().ljust(3).encode() if dot else b'   '
        dir_entry(doff, stem8 + ext3, size, start)
        # write file data
        foff = cluster_off(start)
        img[foff:foff+size] = data
        doff += 32

    # ---- mirror FAT0 -> FAT1 ----
    fat1 = fat_off(1)
    img[fat1:fat1 + fat_size*SECT] = img[fat0:fat0 + fat_size*SECT]

    open(out_path, 'wb').write(img)
    print(f"wrote {out_path} ({len(img)} bytes, {n_clusters} clusters, FAT={fat_size} sectors)")

if __name__ == '__main__':
    if len(sys.argv) < 3:
        print(__doc__); sys.exit(1)
    build(sys.argv[1], sys.argv[2:])
