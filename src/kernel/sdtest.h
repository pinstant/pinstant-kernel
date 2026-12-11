// sdtest.h - make a system card (single SD layout, docs/single-drive.md) and
// the one-shot test flags on the system key (stage 2, section 8).
// GPL-2.0-or-later (this project).
#ifndef SDTEST_H
#define SDTEST_H

#include <stdint.h>
#include <stddef.h>

#define SDTEST_SYS_SECTORS   (2ULL << 30 >> 9)        // p1 = 2 GiB (user decision 2026-12-06)
#define SDTEST_ALIGN         8192                     // partitions on 4 MiB boundaries
#define SDTEST_FLAG_DIR      "1:/system/sdtest"
#define SDTEST_FLAG_MAKE     SDTEST_FLAG_DIR "/make-card"   // repartition the game card, copy the key to p1
#define SDTEST_FLAG_USE      SDTEST_FLAG_DIR "/use-sd"      // one boot with "1:" = the card's p1

// Turn the SD card into a system card: MBR p1 FAT32 PINSTANTSYS (sys_sectors)
// + p2 the rest, p1 formatted and labelled, p2 left for storage.c's own
// format job (volume.json, folders). Erases the whole card. src = a folder
// to copy onto p1 ("1:" on the console, the system key), or 0. tick runs
// often (watchdog, frames). 0 = OK; err says what failed.
int sdcard_make_system(uint64_t sys_sectors, const char *src, void (*tick)(void), char *err, size_t es);

// Copy a folder tree (files and folders under src) into dst, e.g. "1:" ->
// "2:". Skips Windows' own folders. Returns 0 or a FatFs error.
int sdcard_copy_tree(const char *src, const char *dst, void (*tick)(void), uint64_t *bytes);

// At boot, after the system drive is up: act on the one-shot flags (each is
// deleted, and the delete flushed to the key, before anything else).
void sdtest_boot(void (*tick)(void));

#endif
