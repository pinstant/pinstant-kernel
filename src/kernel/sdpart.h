// sdpart.h - the SD card's partition layout: is it a "system card" (the OS
// and games on one SD, docs/single-drive.md)? Plus FatFs's VolToPart table.
// Pure code (no device access of its own): host-tested in test/storage_host.
// GPL-2.0-or-later (this project).
#ifndef SDPART_H
#define SDPART_H

#include <stdint.h>

// FatFs physical drives (diskio, storage.c):
#define SDPART_PD_CARD   0     // EMMC2 SD card, "0:" (games)
#define SDPART_PD_USB    1     // USB system key, "1:" (sysdrive.c)
#define SDPART_PD_SDSYS  2     // the same SD card, for "1:" = its partition 1 (single layout)

#define SDPART_SYS_LABEL "PINSTANTSYS"

struct sdpart {
    int mbr;                   // sector 0 is a partition table (not a VBR, not GPT)
    uint8_t type[4];           // MBR partition types
    uint64_t start[4], count[4];   // LBA, sectors
    int system_card;           // p1 FAT32 labelled PINSTANTSYS + a p2 after it
    char p1_label[12];         // p1's volume label (FAT32 p1 only), "" if none
};

// Reads n sectors at lba into buf; 0 = OK.
typedef int (*sdpart_read_fn)(uint64_t lba, uint32_t n, void *buf);

// Reads sector 0, and p1's boot sector and first root directory sectors
// when p1 is FAT32. total = the card's sector count. Returns 0, or -1 for a
// read error (then out says "not a system card").
int sdpart_scan(sdpart_read_fn rd, uint64_t total, struct sdpart *out);

// One-sector parsers (exposed for tests): the MBR, and a FAT32 boot sector.
int sdpart_parse_mbr(const uint8_t s[512], uint64_t total, struct sdpart *out);

// Where "1:" may come from, by the firmware's /chosen/bootloader/boot-mode.
enum {
    SDPART_SYS_USB_ONLY,       // 4 USB-MSD: the key booted; a system card is only a game card
    SDPART_SYS_SD_FIRST,       // 1 SD: the card's p1; a USB key only if the card is no system card
    SDPART_SYS_USB_FIRST,      // network / unknown: a key if there is one, else the card's p1
};
int sdpart_sys_pref(int boot_mode);
const char *sdpart_pref_name(int pref);

#endif
