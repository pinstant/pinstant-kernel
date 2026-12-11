// sdtest.c - make a system card, copy the system tree onto it, and the
// one-shot single-SD test flags (docs/single-drive.md sections 6 and 8).
//
// FatFs "2:" is the card's p1 (VolToPart: physical drive SDPART_PD_SDSYS,
// partition 1) while "1:" is still the USB key: that is how the key's tree
// reaches the card here, and later the migration and "Repair the system
// partition" (stage 4/5).
//
// GPL-2.0-or-later (this project).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdtest.h"
#include "sdpart.h"
#include "storage.h"
#include "storage_int.h"
#include "../fatfs/ff.h"
#ifndef STORAGE_HOST
#include "sysdrive.h"
#endif

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void mbr_entry(uint8_t *s, int i, int active, uint8_t type, uint64_t start, uint64_t count)
{
    uint8_t *e = s + 446 + 16 * i;
    memset(e, 0, 16);
    e[0] = active ? 0x80 : 0;
    e[1] = 0xFE; e[2] = 0xFF; e[3] = 0xFF;            // CHS: "use LBA"
    e[4] = type;
    e[5] = 0xFE; e[6] = 0xFF; e[7] = 0xFF;
    put32(e + 8, (uint32_t)start);
    put32(e + 12, (uint32_t)count);
}

// Poll storage until the card has been probed again (and settled).
static int wait_card(void (*tick)(void), uint32_t ms)
{
    uint64_t d = st_ms() + ms;
    while (st_ms() < d) {
        storage_poll();
        card_state_t s = storage_state();
        if (storage_system_card() >= 0 && s != CARD_BUSY && s != CARD_NONE) return 0;
        if (tick) tick();
    }
    return -1;
}

static int skip_name(const char *n)
{
    return !strcmp(n, "System Volume Information") || !strcmp(n, "$RECYCLE.BIN");
}

static int copy_file(const char *s, const char *d, uint8_t *buf, size_t bn, void (*tick)(void), uint64_t *bytes)
{
    FIL fs, fd;
    FRESULT r = f_open(&fs, s, FA_READ);
    if (r != FR_OK) return r;
    if ((r = f_open(&fd, d, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) { f_close(&fs); return r; }
    for (;;) {
        UINT br = 0, bw = 0;
        if ((r = f_read(&fs, buf, (UINT)bn, &br)) != FR_OK || !br) break;
        if ((r = f_write(&fd, buf, br, &bw)) != FR_OK) break;
        if (bw != br) { r = FR_DENIED; break; }                 // full
        if (bytes) *bytes += br;
        if (tick) tick();
    }
    f_close(&fs);
    FRESULT c = f_close(&fd);
    return r != FR_OK ? r : c;
}

static int copy_dir(char *s, size_t sl, char *d, size_t dl, uint8_t *buf, size_t bn, void (*tick)(void), uint64_t *bytes)
{
    DIR dir;
    FILINFO fi;
    FRESULT r = f_opendir(&dir, s);
    if (r != FR_OK) return r;
    size_t s0 = strlen(s), d0 = strlen(d);
    while ((r = f_readdir(&dir, &fi)) == FR_OK && fi.fname[0]) {
        if (skip_name(fi.fname)) continue;
        if (s0 + strlen(fi.fname) + 2 > sl || d0 + strlen(fi.fname) + 2 > dl) { r = FR_INVALID_NAME; break; }
        snprintf(s + s0, sl - s0, "/%s", fi.fname);
        snprintf(d + d0, dl - d0, "/%s", fi.fname);
        if (fi.fattrib & AM_DIR) {
            r = f_mkdir(d);
            if (r == FR_EXIST) r = FR_OK;
            if (r == FR_OK) r = copy_dir(s, sl, d, dl, buf, bn, tick, bytes);
        } else {
            r = copy_file(s, d, buf, bn, tick, bytes);
        }
        s[s0] = 0;
        d[d0] = 0;
        if (r != FR_OK) break;
    }
    f_closedir(&dir);
    return r;
}

int sdcard_copy_tree(const char *src, const char *dst, void (*tick)(void), uint64_t *bytes)
{
    char *s = malloc(512), *d = malloc(512);
    uint8_t *buf = malloc(64 * 1024);
    FRESULT r = FR_NOT_ENOUGH_CORE;
    if (s && d && buf) {
        // FatFs names a drive's root "1:" or "1:/"; strip a trailing slash
        snprintf(s, 512, "%s", src);
        snprintf(d, 512, "%s", dst);
        if (strlen(s) > 2 && s[strlen(s) - 1] == '/') s[strlen(s) - 1] = 0;
        if (strlen(d) > 2 && d[strlen(d) - 1] == '/') d[strlen(d) - 1] = 0;
        r = copy_dir(s, 512, d, 512, buf, 64 * 1024, tick, bytes);
    }
    free(s); free(d); free(buf);
    return r;
}

int sdcard_make_system(uint64_t sys_sectors, const char *src, void (*tick)(void), char *err, size_t es)
{
    const storage_dev_t *dev = storage_dev();
    uint64_t total = storage_card_sectors();
    uint64_t p2s = SDTEST_ALIGN + sys_sectors, p2n = total > p2s ? (total - p2s) / SDTEST_ALIGN * SDTEST_ALIGN : 0;
    err[0] = 0;
    if (!dev || !total) { snprintf(err, es, "no card"); return -1; }
    if (p2n < (1ULL << 30 >> 9) || total > 0xFFFFFFFFULL) {
        snprintf(err, es, "card of %llu MB: needs more than %llu MB, at most 2 TB", (unsigned long long)(total >> 11),
                 (unsigned long long)((p2s >> 11) + 1024));
        return -1;
    }
    if (storage_card_release()) { snprintf(err, es, "card busy"); return -1; }
    st_log("sdtest: making a system card: p1 %llu MB, p2 %llu MB", (unsigned long long)(sys_sectors >> 11),
           (unsigned long long)(p2n >> 11));
    // The partition table, written whole (f_fdisk would choose GPT on cards of 128 GiB and up).
    uint8_t sec[512], zero[512];
    memset(sec, 0, sizeof sec);
    memset(zero, 0, sizeof zero);
    mbr_entry(sec, 0, 1, 0x0C, SDTEST_ALIGN, sys_sectors);
    mbr_entry(sec, 1, 0, 0x0C, p2s, p2n);
    sec[510] = 0x55; sec[511] = 0xAA;
    if (dev->write(0, 1, sec) || dev->write(SDTEST_ALIGN, 1, zero) || dev->write(p2s, 1, zero)) {
        snprintf(err, es, "write failed (%s)", dev->error());
        storage_card_reprobe();
        return -1;
    }
    // p1: FAT32, 4 KB clusters, PINSTANTSYS
    size_t wsz = 64 * 1024;
    void *work = malloc(wsz);
    if (!work) { snprintf(err, es, "no memory"); storage_card_reprobe(); return -1; }
    VolToPart[2].pd = SDPART_PD_SDSYS;
    VolToPart[2].pt = 1;
    MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 2, .au_size = 4096 };
    if (tick) tick();
    FRESULT r = f_mkfs("2:", &opt, work, (UINT)wsz);
    free(work);
    FATFS *fs = malloc(sizeof *fs);            // (heap: bss is dear under the pak)
    if (!fs) r = FR_NOT_ENOUGH_CORE;
    if (r == FR_OK) r = f_mount(fs, "2:", 1);
    if (r == FR_OK) r = f_setlabel("2:" SDPART_SYS_LABEL);
    if (r != FR_OK) { snprintf(err, es, "p1 format failed (FatFs %d)", (int)r); f_mount(0, "2:", 0); free(fs); storage_card_reprobe(); return -1; }
    if (src) {
        uint64_t n = 0;
        r = sdcard_copy_tree(src, "2:", tick, &n);
        st_log("sdtest: copied %s to the card's p1: %llu KB (FatFs %d)", src, (unsigned long long)(n >> 10), (int)r);
        if (r != FR_OK) { snprintf(err, es, "copy to p1 failed (FatFs %d)", (int)r); f_mount(0, "2:", 0); free(fs); storage_card_reprobe(); return -1; }
    }
    f_mount(0, "2:", 0);
    free(fs);
    // p2: storage.c sees a system card with a blank p2 and formats it as usual
    storage_card_reprobe();
    if (wait_card(tick, 5000) || storage_system_card() != 1) { snprintf(err, es, "card not seen as a system card"); return -1; }
    if (storage_state() != CARD_READY) {
        if (storage_format_async()) { snprintf(err, es, "p2 format would not start (state %d)", (int)storage_state()); return -1; }
        uint64_t d = st_ms() + 120000;
        while (st_ms() < d && storage_state() == CARD_BUSY) { storage_poll(); if (tick) tick(); }
        if (storage_state() != CARD_READY) { snprintf(err, es, "p2 format failed (state %d)", (int)storage_state()); return -1; }
    }
    st_log("sdtest: system card ready");
    return 0;
}

#ifndef STORAGE_HOST
// Delete a flag and make sure the delete reached the key before acting on it:
// a crash in the test then boots normally next time.
static int take_flag(const char *path)
{
    if (!st_exists(path)) return 0;
    FRESULT r = f_unlink(path);
    int ok = r == FR_OK && sysdrive_flush(5000) && !st_exists(path);
    st_log("sdtest: flag %s: %s", path, ok ? "taken (one-shot)" : "could not be removed: IGNORED");
    return ok;
}

void sdtest_boot(void (*tick)(void))
{
    if (!sysdrive_mounted() || sysdrive_on_sd()) return;
    int make = take_flag(SDTEST_FLAG_MAKE);
    int use = take_flag(SDTEST_FLAG_USE);
    if (!make && !use) return;
    f_unlink(SDTEST_FLAG_DIR);                  // empty now (fails harmlessly if not)
    sysdrive_flush(5000);
    void (*hook)(void) = storage_get_busy_hook();
    storage_set_busy_hook(tick);                // the card's busy time draws the boot logo
    if (make) {
        // the card's first probe, then the work
        if (wait_card(tick, 5000)) st_log("sdtest: no card to make a system card from");
        else {
            char err[96];
            uint64_t t0 = st_ms();
            int r = sdcard_make_system(SDTEST_SYS_SECTORS, SYS_DRV, tick, err, sizeof err);
            st_log("sdtest: make-card %s in %llu ms%s%s", r ? "FAILED" : "done", (unsigned long long)(st_ms() - t0), r ? ": " : "", err);
        }
    }
    if (use) {
        int r = sysdrive_use_sd_once(tick);
        st_log("sdtest: use-sd: %s", r == 0 ? "\"1:\" is the SD card's partition 1 for this boot"
                                    : r == -1 ? "no usable system card: back on the USB key" : "no system drive at all");
    }
    storage_set_busy_hook(hook);
}
#endif
