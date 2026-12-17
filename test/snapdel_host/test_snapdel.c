// test_snapdel.c - host test of the background snapshot removal
// (src/kernel/snapdel.c) over FatFs on an in-memory card, FAT32 and exFAT.
// GPL-2.0-or-later.
//
//   quit: the snapshot is invisible at once, its files go over later steps
//   relaunch during the removal: a fresh snapshot of the same game survives
//   re-suspend + quit again during the removal: two tombstones, no clash
//   a tombstone name left from before a reboot: the next one skips it
//   boot sweep: leftover tombstones go after the card (re)mounts
//   other games' snapshots are never touched
//   cost: card reads/writes of the quit itself and of the largest step,
//         against f_unlink of the same snapshot (the old quit)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include "../../src/fatfs/ff.h"
#include "../../src/fatfs/diskio.h"
#include "../../src/kernel/snapdel.h"
#include "../../src/kernel/suspend.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

// ---- in-memory card + the storage calls snapdel.c uses ----
#define SECS (448u * 2048u)               // 448 MB
static uint8_t *img;
static unsigned long n_rd, n_wr;
static int mounted;
static uint32_t gen = 1;
static uint64_t now_ms;
static int quiet;

PARTITION VolToPart[FF_VOLUMES] = { { 0, 0 }, { 1, 0 }, { 2, 0 } };
DSTATUS disk_initialize(BYTE pd) { return pd ? STA_NOINIT : 0; }
DSTATUS disk_status(BYTE pd) { return pd ? STA_NOINIT : 0; }
DRESULT disk_read(BYTE pd, BYTE *b, LBA_t s, UINT n) { if (pd || s + n > SECS) return RES_PARERR; memcpy(b, img + s * 512, n * 512); n_rd += n; return RES_OK; }
DRESULT disk_write(BYTE pd, const BYTE *b, LBA_t s, UINT n) { if (pd || s + n > SECS) return RES_PARERR; memcpy(img + s * 512, b, n * 512); n_wr += n; return RES_OK; }
DRESULT disk_ioctl(BYTE pd, BYTE cmd, void *b)
{
    if (pd) return RES_PARERR;
    if (cmd == GET_SECTOR_COUNT) *(LBA_t *)b = SECS;
    else if (cmd == GET_SECTOR_SIZE) *(WORD *)b = 512;
    else if (cmd == GET_BLOCK_SIZE) *(DWORD *)b = 1;
    return RES_OK;
}
DWORD get_fattime(void) { return (DWORD)(46 << 25) | (12 << 21) | (11 << 16); }
void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }
int storage_mounted(void) { return mounted; }
uint32_t storage_generation(void) { return gen; }
uint64_t st_ms(void) { return now_ms; }
void st_log(const char *fmt, ...) { if (quiet) return; va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); printf("\n"); va_end(a); }

static FATFS fs;
static void card_mount(void) { CHECK(f_mount(&fs, "0:", 1) == FR_OK); mounted = 1; gen++; }

static void put_file(const char *path, uint64_t size, uint8_t fill)
{
    FIL f;
    static uint8_t buf[1 << 16];
    memset(buf, fill, sizeof buf);
    CHECK(f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK);
    UINT bw;
    for (uint64_t done = 0; done < size; ) {
        UINT k = size - done > sizeof buf ? (UINT)sizeof buf : (UINT)(size - done);
        CHECK(f_write(&f, buf, k, &bw) == FR_OK && bw == k);
        done += k;
    }
    CHECK(f_close(&f) == FR_OK);
}
// A snapshot folder as suspend.c writes it: suspend.pss + the still.
static void put_snapshot(const char *key, uint64_t size, uint8_t fill)
{
    char p[200];
    f_mkdir("/pinstant");
    f_mkdir(SUSPEND_DIR);
    snprintf(p, sizeof p, SUSPEND_DIR "/%s", key);
    f_mkdir(p);
    snprintf(p, sizeof p, SUSPEND_DIR "/%s/suspend.pss", key);
    put_file(p, size, fill);
    snprintf(p, sizeof p, SUSPEND_DIR "/%s/still.plv", key);
    put_file(p, 300 * 1024, fill);
}
// suspend_exists() without the header check: suspend.pss is there.
static int exists(const char *key)
{
    char p[200];
    FILINFO fi;
    snprintf(p, sizeof p, SUSPEND_DIR "/%s/suspend.pss", key);
    return f_stat(p, &fi) == FR_OK;
}
static int first_byte_is(const char *key, uint8_t v)
{
    char p[200];
    FIL f;
    uint8_t b = 0;
    UINT br;
    snprintf(p, sizeof p, SUSPEND_DIR "/%s/suspend.pss", key);
    if (f_open(&f, p, FA_READ) != FR_OK) return 0;
    int ok = f_read(&f, &b, 1, &br) == FR_OK && br == 1 && b == v;
    f_close(&f);
    return ok;
}
// What suspend_scan lists: folders that are not tombstones.
static int listed(const char *key)
{
    DIR d;
    FILINFO fi;
    int found = 0;
    if (f_opendir(&d, SUSPEND_DIR) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0])
        if ((fi.fattrib & AM_DIR) && !snapdel_is_tombstone(fi.fname) && !strcmp(fi.fname, key)) found = 1;
    f_closedir(&d);
    return found;
}
static int tombstones(void)
{
    DIR d;
    FILINFO fi;
    int n = 0;
    if (f_opendir(&d, SUSPEND_DIR) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (snapdel_is_tombstone(fi.fname)) n++;
    f_closedir(&d);
    return n;
}
static uint64_t free_bytes(void)
{
    DWORD fre;
    FATFS *f;
    CHECK(f_getfree("0:", &fre, &f) == FR_OK);
    return (uint64_t)fre * f->csize * 512;
}

// Run steps until idle; -> steps taken. Records the largest step's card I/O.
static unsigned long max_rd, max_wr;
static int drain(int limit)
{
    int n = 0;
    max_rd = max_wr = 0;
    while (n < limit) {
        unsigned long r0 = n_rd, w0 = n_wr;
        int did = snapdel_step();
        if (n_rd - r0 > max_rd) max_rd = n_rd - r0;
        if (n_wr - w0 > max_wr) max_wr = n_wr - w0;
        if (!did) break;
        n++;
    }
    return n;
}

#define SNAP (160ull << 20)               // a 160 MB snapshot (Quake-sized)

static void run(const char *name, BYTE fmt, DWORD au)
{
    printf("== %s, %lu KB clusters ==\n", name, (unsigned long)(au / 1024));
    memset(img, 0, (size_t)SECS * 512);
    static uint8_t work[1 << 16];
    MKFS_PARM opt = { fmt, 0, 0, 0, au };
    CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    card_mount();
    drain(10);                                       // the mount sweep finds nothing

    // ---- the old quit, for the cost comparison: f_unlink of the snapshot ----
    put_snapshot("com.test.old", SNAP, 1);
    unsigned long r0 = n_rd, w0 = n_wr;
    CHECK(f_unlink(SUSPEND_DIR "/com.test.old/suspend.pss") == FR_OK);
    unsigned long old_rd = n_rd - r0, old_wr = n_wr - w0;
    f_unlink(SUSPEND_DIR "/com.test.old/still.plv");
    f_unlink(SUSPEND_DIR "/com.test.old");

    // ---- quit: invisible at once, gone after the steps; others untouched ----
    put_snapshot("com.test.other", 20ull << 20, 7);  // somebody else's suspended game
    put_snapshot("com.test.doom", SNAP, 2);
    uint64_t free0 = free_bytes();
    r0 = n_rd; w0 = n_wr;
    CHECK(snapdel_retire("com.test.doom") == 0);
    unsigned long q_rd = n_rd - r0, q_wr = n_wr - w0;
    CHECK(!exists("com.test.doom"));
    CHECK(!listed("com.test.doom"));
    CHECK(tombstones() == 1);
    CHECK(snapdel_pending());
    {   // the space budget counts the tombstone as space being freed
        DIR d; FILINFO fi; uint64_t dying = 0;
        CHECK(f_opendir(&d, SUSPEND_DIR) == FR_OK);
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) dying += snapdel_bytes(fi.fname);
        f_closedir(&d);
        CHECK(dying == SNAP + 300 * 1024);
        snapdel_step();                              // part of it freed: free + dying stays about the same
        CHECK(f_opendir(&d, SUSPEND_DIR) == FR_OK);
        uint64_t dying2 = 0;
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) dying2 += snapdel_bytes(fi.fname);
        f_closedir(&d);
        CHECK(dying2 < dying);
        uint64_t sum0 = free0 + dying, sum1 = free_bytes() + dying2;
        CHECK(sum1 + (1u << 20) >= sum0 && sum1 <= sum0 + (1u << 20));
    }
    int steps = drain(200) + 1;
    printf("  quit: %lu reads + %lu writes (old quit: %lu + %lu); then %d background steps, largest %lu reads + %lu writes\n",
           q_rd, q_wr, old_rd, old_wr, steps, max_rd, max_wr);
    CHECK(q_rd + q_wr < 40);
    CHECK(tombstones() == 0);
    CHECK(!snapdel_pending());
    CHECK(exists("com.test.other") && first_byte_is("com.test.other", 7));
    CHECK(free_bytes() >= free0 + SNAP);

    // ---- relaunch during the removal: the game starts fresh, suspends again ----
    put_snapshot("com.test.doom", SNAP, 2);
    CHECK(snapdel_retire("com.test.doom") == 0);
    snapdel_step();
    CHECK(!exists("com.test.doom"));                // the relaunch finds nothing to resume
    put_snapshot("com.test.doom", 30ull << 20, 3);  // and its new suspend writes a fresh folder
    drain(200);
    CHECK(exists("com.test.doom") && first_byte_is("com.test.doom", 3));
    CHECK(listed("com.test.doom"));
    CHECK(tombstones() == 0);

    // ---- re-suspend + quit again while the first removal is going ----
    put_snapshot("com.test.quake", SNAP, 4);
    CHECK(snapdel_retire("com.test.quake") == 0);
    snapdel_step();
    put_snapshot("com.test.quake", 40ull << 20, 5); // resumed fresh, suspended again
    CHECK(exists("com.test.quake") && first_byte_is("com.test.quake", 5));
    CHECK(snapdel_retire("com.test.quake") == 0);   // and quit again: a second tombstone
    CHECK(tombstones() == 2);
    CHECK(!exists("com.test.quake"));
    drain(400);
    CHECK(tombstones() == 0);
    CHECK(exists("com.test.doom") && first_byte_is("com.test.doom", 3));
    CHECK(exists("com.test.other") && first_byte_is("com.test.other", 7));

    // ---- a tombstone name left from before a reboot is skipped ----
    {
        char p[200];
        for (unsigned i = 0; i < 40; i++) {         // whatever the counter is at, some of these are next
            snprintf(p, sizeof p, SUSPEND_DIR "/" SNAPDEL_PREFIX "com.test.doom-%u", i);
            f_mkdir(p);
        }
        CHECK(snapdel_retire("com.test.doom") == 0);
        CHECK(!exists("com.test.doom"));
        CHECK(tombstones() == 41);
        // the stray empty tombstones are swept too
        drain(400);
        CHECK(tombstones() == 0);
    }
    CHECK(snapdel_retire("com.test.none") == 1);    // no snapshot: nothing to do

    // ---- boot sweep: tombstones left by a power cut mid-removal ----
    put_snapshot("com.test.cookie", SNAP, 6);
    CHECK(f_rename(SUSPEND_DIR "/com.test.cookie", SUSPEND_DIR "/" SNAPDEL_PREFIX "com.test.cookie-0") == FR_OK);
    {
        FIL f;                                       // half removed already
        CHECK(f_open(&f, SUSPEND_DIR "/" SNAPDEL_PREFIX "com.test.cookie-0/suspend.pss", FA_WRITE) == FR_OK);
        CHECK(f_lseek(&f, SNAP / 2) == FR_OK && f_truncate(&f) == FR_OK);
        f_close(&f);
    }
    put_snapshot("com.test.keep", 10ull << 20, 8);
    f_mount(0, "0:", 0);                             // power off; nothing pending in this boot
    mounted = 0;
    snapdel_step();                                  // no card: idle
    card_mount();                                    // boot: the card mounts (new generation)
    CHECK(tombstones() == 1);
    {   // the chore's pacing: idle until the generation poll, then steps
        quiet = 1;
        for (int i = 0; i < 2000 && tombstones(); i++) { now_ms += 10; snapdel_chore(); }
        quiet = 0;
    }
    CHECK(tombstones() == 0);
    CHECK(exists("com.test.keep") && first_byte_is("com.test.keep", 8));
    CHECK(exists("com.test.other") && first_byte_is("com.test.other", 7));
    f_mount(0, "0:", 0);
    mounted = 0;
}

int main(void)
{
    img = malloc((size_t)SECS * 512);
    if (!img) return 2;
    run("FAT32", FM_FAT32, 4096);                    // FAT32 needs 65525+ clusters: small ones on a small image
    run("exFAT", FM_EXFAT, 32768);
    free(img);
    printf(fails ? "snapdel_host: %d FAILED\n" : "snapdel_host: all passed\n", fails);
    return fails != 0;
}
