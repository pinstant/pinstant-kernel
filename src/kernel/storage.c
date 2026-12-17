#if defined(STORAGE_HOST)
#define FS_GUARD ((void)0)
#define FS_TRY_GUARD(ok) int ok = 1
#else
#include "subsystem_guard.h"
#endif
// storage.c - SD card detection, mount, volume checks, format/adopt jobs,
// FatFs disk I/O. See storage.h (UI API) and PLATFORM_PLAN.md section 3.
//
// One state machine on the main loop:
//   NOCARD --(every 1 s)--> PROBING --ready--> mount + classify
//     -> UNREADABLE / FOREIGN / READY / NEWER, then a CMD13 "alive?" every 1 s
//     (a failed check = card removed -> unmount -> NOCARD).
//   Jobs (format, adopt) run inside storage_poll(); long FatFs work
//   calls st_busy_tick(), which runs the busy hook so frames keep coming.
//   The inbox install runs a slice per storage_poll() instead (agent E:
//   games_install_step, at most st.slice_us of work per frame).
//
// GPL-2.0-or-later (this project).


#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "emmc2.h"
#include "sdpart.h"         // agent E: system cards (OS + games on one SD)
#include "blkq.h"
/* Older host fixtures deliberately link storage without migration support. */
extern void sdmigrate_kernel_init(void) __attribute__((weak));
extern void sdmigrate_poll(void) __attribute__((weak));
extern int sdmigrate_active(void) __attribute__((weak));
static int migration_active(void) { return sdmigrate_active && sdmigrate_active(); }
#include "../fatfs/diskio.h"
#include "../lib/json.h"
#if !defined(STORAGE_HOST) || defined(SYSUPDATE_HOST)
#include "sysdrive.h"       // FatFs drive 1 = USB system drive (agent E)
#endif

#ifdef STORAGE_HOST
#include <time.h>
uint64_t st_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
uint64_t st_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}
void st_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("[storage] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
static const storage_dev_t *dev;
#else
#include "kernel.h"
#include "dbg.h"
uint64_t st_ms(void) { return read_cntpct() * 1000ULL / read_cntfrq(); }
uint64_t st_us(void)
{
    uint64_t c = read_cntpct(), f = read_cntfrq();
    return c / f * 1000000ULL + c % f * 1000000ULL / f;
}
void st_log(const char *fmt, ...)
{
    char b[DBG_LINE_LEN + 1];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    dbg_log(b);
}
static const storage_dev_t emmc2_dev = {
    emmc2_probe_start, emmc2_probe_step, emmc2_alive, emmc2_stop,
    emmc2_read, emmc2_write, emmc2_sectors, emmc2_error, emmc2_desc, emmc2_identity,
    emmc2_write_start, emmc2_write_poll
};
static const storage_dev_t *dev = &emmc2_dev;
#endif

static void sdq_drop(void);
void storage_set_dev(const storage_dev_t *d) { sdq_drop(); dev = d; }
const storage_dev_t *storage_dev(void) { return dev; }

// ------------------------------------------------------------ wall clock ---
static int64_t wall_base;          // unix seconds at wall_ms
static uint64_t wall_ms;
int64_t st_wall_time(void)
{
    if (!wall_base) return 0;
    return wall_base + (int64_t)((st_ms() - wall_ms) / 1000);
}
void st_set_wall_time(int64_t t) { wall_base = t; wall_ms = st_ms(); }

static void civil(int64_t t, int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    int64_t days = t / 86400, rem = t % 86400;
    if (rem < 0) { rem += 86400; days--; }
    *h = (int)(rem / 3600); *mi = (int)(rem % 3600 / 60); *s = (int)(rem % 60);
    // Howard Hinnant's civil_from_days
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*mo <= 2));
}

DWORD get_fattime(void)
{
    int64_t t = st_wall_time();
    if (!t) return ((DWORD)(2026 - 1980) << 25) | (1u << 21) | (1u << 16);   // 2026-01-01
    int y, mo, d, h, mi, s;
    civil(t, &y, &mo, &d, &h, &mi, &s);
    if (y < 1980) y = 1980;
    return ((DWORD)(y - 1980) << 25) | ((DWORD)mo << 21) | ((DWORD)d << 16) |
           ((DWORD)h << 11) | ((DWORD)mi << 5) | ((DWORD)s >> 1);
}

static void iso8601(int64_t t, char out[24])
{
    int y, mo, d, h, mi, s;
    if (!t) t = 1767225600;            // 2026-01-01 when no clock is known
    civil(t, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, 24, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, h, mi, s);
}

// ------------------------------------------------------------- state ---
enum { S_NOCARD, S_PROBING, S_MOUNTED, S_FAILED, S_JOB };
enum { J_NONE, J_FORMAT, J_ADOPT, J_INSTALL };

static struct {
    int s;
    card_state_t pub;
    storage_info_t info;
    uint32_t gen;
    uint64_t next_ms;
    int fails;
    int job;
    int progress;
    uint64_t job_t0;
    void (*busy_hook)(void);
    uint64_t last_hook;
    int in_hook;
    int in_poll;
    FATFS fs;
    int mounted;
    uint32_t slice_us;         // agent E: install work per storage_poll (0 = default)
    uint32_t pmax_us[4];       // longest storage_poll per kind (PK_*), logged every 20 s
    uint64_t pmax_t;
    struct sdpart part;        // agent E: the card's partitions (system card: "0:" = p2)
    int probed;                // a probe has ended since boot (card or not)
} st;

// (agent E) -1 = no probe has ended yet, 0 = no system card, 1 = a system
// card is in and probed ("1:" may be its p1; docs/single-drive.md).
int storage_system_card(void)
{
    FS_GUARD;
    if (!st.probed) return -1;
    return st.part.system_card && (st.s == S_MOUNTED) ? 1 : 0;
}
uint64_t storage_card_sectors(void) { return dev && dev->sectors() ? dev->sectors() : 0; }

// (agent E) A game's frame pays for storage_poll: an install gets a small
// slice while a game runs and a larger one under the dashboard (abi.c pump).
#define SLICE_DEFAULT_US 8000
void storage_set_slice_us(uint32_t us) { st.slice_us = us; }

void storage_set_busy_hook(void (*hook)(void)) { st.busy_hook = hook; }
void (*storage_get_busy_hook(void))(void) { return st.busy_hook; }

void st_busy_tick(void)
{
#ifdef BOOT_WATCHDOG
    // (agent E) long card jobs (an inbox install runs whole inside one
    // storage_poll) must keep the 15 s watchdog fed even with no busy hook
    // (SDK shells set none): a 7.6 MB install reset the console mid-tryboot.
    pi_watchdog_arm(15 << 16);
#endif
#if !defined(HOST) && !defined(STORAGE_HOST)
    // Disk I/O may now run on core 0. A foreground painter/network callback
    // cannot run there or under FS/USB/NET (NET must precede those locks).
    // Public foreground file entries service the hook before taking L_FS.
    if (spin_live && (!smp_on_fg_core() || spin_held_by_me(L_FS) ||
                     spin_held_by_me(L_USB) || spin_held_by_me(L_NET))) return;
#endif
    uint64_t now = st_ms();
    if (!st.busy_hook || st.in_hook || now - st.last_hook < 30) return;
    st.last_hook = now;
    st.in_hook = 1;
    st.busy_hook();
    st.in_hook = 0;
}
void st_set_progress(int p) { if (p != st.progress) { st.progress = p; } }
void st_set_busy_text(const char *s)
{
    strncpy(st.info.busy_text, s, sizeof st.info.busy_text - 1);
    st.info.busy_text[sizeof st.info.busy_text - 1] = 0;
    st.gen++;
}

static void set_pub(card_state_t p)
{
    if (st.pub != p) {
        static const char *names[] = { "none", "busy", "unreadable", "foreign", "ready", "newer", "error" };
        st_log("sd: card %s", names[p]);
    }
    st.pub = p;
    st.info.state = p;
    st.gen++;
}

// sd-stall: these run on every frame (the ABI pump, the dashboard's calls)
// and read single words that only change under L_FS: no lock, so a frame
// never waits behind the card work core 0 does with it held.
#define ST_LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
card_state_t storage_state(void) { return ST_LOAD(st.pub); }
uint32_t storage_generation(void) { return ST_LOAD(st.gen); }
int storage_progress(void) { return ST_LOAD(st.job) ? ST_LOAD(st.progress) : -1; }

// sd-stall: the dashboard reads this every few frames. With L_FS held by
// another core (an install unit on core 0) it gets the copy the last
// reader took (a seqlock: written only with L_FS held) instead of waiting.
static storage_info_t info_snap;
static uint32_t info_seq;
void storage_info(storage_info_t *out)
{
    {
        FS_TRY_GUARD(fs_ok);
        if (fs_ok) {
            *out = st.info;
            out->state = st.pub;
            __atomic_store_n(&info_seq, info_seq + 1, __ATOMIC_RELEASE);   // odd: being written
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            info_snap = *out;
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            __atomic_store_n(&info_seq, info_seq + 1, __ATOMIC_RELEASE);
            return;
        }
    }
    for (int tries = 0; tries < 100; tries++) {
        uint32_t s0 = __atomic_load_n(&info_seq, __ATOMIC_ACQUIRE);
        if (!s0) break;                           // no copy yet
        if (s0 & 1) continue;
        *out = info_snap;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&info_seq, __ATOMIC_ACQUIRE) == s0) return;
    }
    FS_GUARD;                                     // no usable copy: wait as before
    *out = st.info;
    out->state = st.pub;
}

// ----------------------------------------------------------- FatFs glue ---
static uint64_t io_errors;
/* One queue for the physical SD: both pdrv0 (games) and pdrv2 (system)
 * share ordering and read overlays. Memory is heap-owned, not a new fixed
 * physical reservation. Synchronous image devices keep the old path. */
#define SDQ_SECTORS 8192
#ifndef USE_SD_ASYNC
#define USE_SD_ASYNC 0 /* enable only in a controlled hardware-validation build first */
#endif
static struct blkq sdq;
static uint64_t sdq_last_read;
static int sdq_start(void *ctx, uint64_t lba, uint32_t n, const void *data)
{ (void)ctx; return dev->write_start(lba, n, data); }
static int sdq_poll_backend(void *ctx) { (void)ctx; return dev->write_poll(); }
static int sdq_init(void)
{
    if (!USE_SD_ASYNC) return 0;
    if (!dev->write_start || !dev->write_poll) return 0;
    if (sdq.capacity) return 1;
    struct blkq_slot *slots = calloc(SDQ_SECTORS, sizeof *slots);
    void *data = malloc((size_t)SDQ_SECTORS * 512);
    if (!slots || !data) { free(slots); free(data); return -1; }
    struct blkq_ops ops = { sdq_start, sdq_poll_backend };
    blkq_init(&sdq, slots, data, SDQ_SECTORS, 8, ops, NULL);
    return 1;
}
static void sdq_drop(void)
{
    if (sdq.capacity) {
        uint32_t lost = blkq_drop(&sdq);
        if (lost) st_log("sd: removed: dropping %u queued sectors (not durable)", lost);
    }
}
static void sdq_service(int force)
{
    if (!sdq.capacity || !sdq.count || sdq.error) return;
    uint64_t end = st_us() + 500;
    do {
        /* A read miss holds new commands for one frame; in-flight commands
         * cannot be cancelled while the card is programming. */
        int allow = force || sdq.count > SDQ_SECTORS / 2 || st_us() - sdq_last_read >= 16000;
        int r = blkq_poll(&sdq, allow);
        if (r < 0) { io_errors++; break; }
        if (!r) break; /* DAT0/card busy: return to the frame, never spin */
        if (!allow && !sdq.flying) break;
    } while (sdq.count && st_us() < end);
}
int storage_write_pending(void) { return (int)__atomic_load_n(&sdq.count, __ATOMIC_ACQUIRE); }   // (lock-free: sd-stall)
int storage_write_flush(uint32_t stall_ms)
{
    FS_GUARD;
    uint64_t last = st_ms(); uint32_t count = sdq.count;
    while (sdq.count && !sdq.error) {
        sdq_service(1); st_busy_tick();
        if (sdq.count < count) { count = sdq.count; last = st_ms(); }
        if (st_ms() - last >= stall_ms) return 0;
    }
    return !sdq.error && !sdq.count;
}
static int sdq_write(uint64_t lba, uint32_t n, const void *data)
{
    int enabled = sdq_init();
    if (enabled < 0) return -1;
    if (!enabled) return dev->write(lba, n, data);
    const uint8_t *p = data;
    while (n) {
        uint32_t take = n < SDQ_SECTORS ? n : SDQ_SECTORS;
        uint64_t last = st_ms(); uint32_t before = sdq.count;
        while (take > sdq.capacity - sdq.count && !sdq.error) {
            sdq_service(1); st_busy_tick();
            if (sdq.count < before) { before = sdq.count; last = st_ms(); }
            if (st_ms() - last > 5000) return -1;
        }
        if (blkq_write(&sdq, lba, take, p)) return -1;
        lba += take; n -= take; p += (size_t)take * 512;
    }
    return 0;
}

DSTATUS disk_status(BYTE pdrv)
{
    FS_GUARD;
#if !defined(STORAGE_HOST) || defined(SYSUPDATE_HOST)   // storage_host has no system drive
    if (pdrv == 1) return (DSTATUS)sysdrive_disk_status();
#endif
    if (pdrv == SDPART_PD_SDSYS) return dev && dev->sectors() ? 0 : STA_NOINIT;   // "1:" on the card's p1 (agent E)
    if (pdrv || !dev || !dev->sectors()) return STA_NOINIT;
    return st.info.read_only ? STA_PROTECT : 0;     // CARD_NEWER: FatFs refuses writes
}
DSTATUS disk_initialize(BYTE pdrv) {
    FS_GUARD; return disk_status(pdrv); }

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    FS_GUARD;
#if !defined(STORAGE_HOST) || defined(SYSUPDATE_HOST)   // storage_host has no system drive
    if (pdrv == 1) return (DRESULT)sysdrive_disk_read(buff, sector, count);
#endif
    if (pdrv == SDPART_PD_SDSYS) pdrv = 0;    // the same card; FatFs adds p1's offset
    if (pdrv || !dev || !dev->sectors()) return RES_NOTRDY;
    st_busy_tick();
    if (sdq.capacity && blkq_overlay(&sdq, sector, count, buff, 1)) return RES_OK;
    sdq_last_read = st_us();
    while (sdq.flying && !sdq.error) { sdq_service(0); st_busy_tick(); }
    if (sdq.error) return RES_ERROR;
    if (dev->read(sector, count, buff)) { io_errors++; return RES_ERROR; }
    if (sdq.capacity) blkq_overlay(&sdq, sector, count, buff, 0);
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    FS_GUARD;
#if !defined(STORAGE_HOST) || defined(SYSUPDATE_HOST)   // storage_host has no system drive
    if (pdrv == 1) return (DRESULT)sysdrive_disk_write(buff, sector, count);
#endif
    if (pdrv == SDPART_PD_SDSYS) {            // "1:" = p1: not the game card's read-only/format state
        if (!dev || !dev->sectors()) return RES_NOTRDY;
        if (sdq_write(sector, count, buff)) { io_errors++; return RES_ERROR; }
        return RES_OK;
    }
    if (pdrv || !dev || !dev->sectors()) return RES_NOTRDY;
    if (st.info.read_only) return RES_WRPRT;
    st_busy_tick();
    if (st.job == J_FORMAT) {
        // f_mkfs gives no progress: estimate from elapsed time (~0..90 %)
        uint64_t el = st_ms() - st.job_t0;
        int p = (int)(el / 20);
        st_set_progress(p > 900 ? 900 : p);
    }
    if (sdq_write(sector, count, buff)) { io_errors++; return RES_ERROR; }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    FS_GUARD;
#if !defined(STORAGE_HOST) || defined(SYSUPDATE_HOST)   // storage_host has no system drive
    if (pdrv == 1) return (DRESULT)sysdrive_disk_ioctl(cmd, buff);
#endif
    if (pdrv == SDPART_PD_SDSYS) pdrv = 0;
    if (pdrv || !dev || !dev->sectors()) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC: if (sdq.capacity) blkq_barrier(&sdq); return sdq.error ? RES_ERROR : RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)buff = (LBA_t)dev->sectors(); return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buff = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)buff = 8192; return RES_OK;   // 4 MiB erase/alloc unit
    }
    return RES_PARERR;
}

// ---------------------------------------------------------- file helpers ---
int st_exists(const char *path)
{
    FILINFO fi;
    return f_stat(path, &fi) == FR_OK;
}

int st_mkdir_p(const char *path)
{
    char p[256];
    size_t n = strlen(path);
    if (n >= sizeof p) return FR_INVALID_NAME;
    memcpy(p, path, n + 1);
    for (size_t i = 1; i <= n; i++) {
        if (p[i] == '/' || p[i] == 0) {
            char c = p[i];
            p[i] = 0;
            FRESULT r = f_mkdir(p);
            if (r != FR_OK && r != FR_EXIST) return r;
            p[i] = c;
        }
    }
    return FR_OK;
}

int st_rm_rf(const char *path)
{
    FILINFO fi;
    FRESULT r = f_stat(path, &fi);
    if (r == FR_NO_FILE || r == FR_NO_PATH) return FR_OK;
    if (r != FR_OK) return r;
    if (fi.fattrib & AM_DIR) {
        DIR d;
        char *child = malloc(512);
        if (!child) return FR_NOT_ENOUGH_CORE;
        for (;;) {
            // reopen each round: deleting while iterating is not allowed
            if ((r = f_opendir(&d, path)) != FR_OK) break;
            r = f_readdir(&d, &fi);
            f_closedir(&d);
            if (r != FR_OK || !fi.fname[0]) break;
            snprintf(child, 512, "%s/%s", path, fi.fname);
            st_busy_tick();
            if ((r = st_rm_rf(child)) != FR_OK) break;
        }
        free(child);
        if (r != FR_OK) return r;
    }
    if (fi.fattrib & AM_RDO) f_chmod(path, 0, AM_RDO);
    return f_unlink(path);
}

void guest_theme_path_changed(const char *path) __attribute__((weak));
int st_write_atomic(const char *path, const void *data, size_t n)
{
    char tmp[260];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FIL f;
    FRESULT r = f_open(&f, tmp, FA_CREATE_ALWAYS | FA_WRITE);
    if (r != FR_OK) return r;
    UINT bw = 0;
    r = f_write(&f, data, (UINT)n, &bw);
    if (r == FR_OK && bw != n) r = FR_DENIED;          // disk full
    if (r == FR_OK) r = f_sync(&f);
    FRESULT rc = f_close(&f);
    if (r == FR_OK) r = rc;
    if (r != FR_OK) { f_unlink(tmp); return r; }
    // FatFs can't rename over an existing file: remove, then rename. A crash
    // in between leaves only <path>.tmp, which st_read_file() falls back to.
    r = f_unlink(path);
    if (r != FR_OK && r != FR_NO_FILE) return r;
    r=f_rename(tmp,path);
    if(r==FR_OK&&guest_theme_path_changed)guest_theme_path_changed(path);
    return r;
}

static void *read_one(const char *path, size_t max, size_t *n)
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return 0;
    FSIZE_t sz = f_size(&f);
    if (sz > max) { f_close(&f); return 0; }
    char *b = malloc((size_t)sz + 1);
    UINT br = 0;
    if (!b || f_read(&f, b, (UINT)sz, &br) != FR_OK || br != sz) { free(b); f_close(&f); return 0; }
    f_close(&f);
    b[sz] = 0;
    if (n) *n = (size_t)sz;
    return b;
}

void *st_read_file(const char *path, size_t max, size_t *n)
{
    void *b = read_one(path, max, n);
    if (b) return b;
    char tmp[260];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!st_exists(path) && st_exists(tmp) && st.info.read_only == 0) {
        // interrupted atomic write: the .tmp is complete (it was synced
        // before the old file was removed)
        if (f_rename(tmp, path) == FR_OK) return read_one(path, max, n);
    }
    return read_one(tmp, max, n);
}

// ----------------------------------------------------------- volume ---
static void make_uuid(char out[40])
{
    static uint64_t x;
    x ^= st_ms() * 0x9E3779B97F4A7C15ULL ^ (uint64_t)(uintptr_t)&x;
#ifndef STORAGE_HOST
    x ^= read_cntpct();
#endif
    if (dev && dev->sectors()) x ^= dev->sectors() << 17;
    uint8_t b[16];
    for (int i = 0; i < 16; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        b[i] = (uint8_t)(x >> 24);
    }
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    snprintf(out, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static int write_volume_json(const char *label)
{
    char uuid[40], when[24], lab[64], js[256];
    make_uuid(uuid);
    iso8601(st_wall_time(), when);
    json_escape(lab, sizeof lab, label);
    int n = snprintf(js, sizeof js,
                     "{\"format\":%d,\"volume_id\":\"%s\",\"created\":\"%s\",\"label\":%s}\n",
                     PIN_FORMAT, uuid, when, lab);
    return st_write_atomic(PIN_VOLUME, js, (size_t)n);
}

static int create_layout(void)
{
    static const char *dirs[] = { PIN_DIR, PIN_GAMES, PIN_SAVES, PIN_MEDIA, PIN_CACHE, PIN_INBOX };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        int r = st_mkdir_p(dirs[i]);
        if (r != FR_OK) return r;
    }
    return FR_OK;
}

static void unmount(void)
{
    if (st.mounted) {
        games_on_unmount();
        f_mount(0, "", 0);
        st.mounted = 0;
    }
}

static void fill_fs_info(void)
{
    static const card_fs_t map[] = { CARD_FS_NONE, CARD_FS_FAT12, CARD_FS_FAT16, CARD_FS_FAT32, CARD_FS_EXFAT };
    st.info.fs = st.fs.fs_type <= 4 ? map[st.fs.fs_type] : CARD_FS_NONE;
    DWORD fre = 0;
    FATFS *fsp;
    if (f_getfree("", &fre, &fsp) == FR_OK)
        st.info.free_bytes = (uint64_t)fre * fsp->csize * 512;
    char lab[24];
    DWORD vsn;
    if (f_getlabel("", lab, &vsn) == FR_OK) {
        strncpy(st.info.label, lab, sizeof st.info.label - 1);
        st.info.label[sizeof st.info.label - 1] = 0;
    }
}

// (agent E) A system card (docs/single-drive.md: MBR, p1 FAT32 PINSTANTSYS,
// p2 the games) has "0:" on p2, so the games side never sees or formats p1.
// Anything else keeps FatFs's own search (pt 0), as before.
static int part_read(uint64_t lba, uint32_t n, void *buf) { return dev->read(lba, n, buf); }
static void scan_partitions(void)
{
    if (sdpart_scan(part_read, dev->sectors(), &st.part)) { io_errors++; memset(&st.part, 0, sizeof st.part); }
    VolToPart[0].pd = SDPART_PD_CARD;
    VolToPart[0].pt = st.part.system_card ? 2 : 0;
    if (st.part.system_card) {
        st.info.size_bytes = st.part.count[1] * 512;
        st_log("sd: system card: p1 %llu MB \"%s\", p2 %llu MB (type %02x) = games",
               (unsigned long long)(st.part.count[0] / 2048), st.part.p1_label,
               (unsigned long long)(st.part.count[1] / 2048), st.part.type[1]);
    }
}

// Mount and decide UNREADABLE / FOREIGN / READY / NEWER.
static void classify(void)
{
    memset(&st.info, 0, sizeof st.info);
    st.info.size_bytes = dev->sectors() * 512;
    unmount();
    scan_partitions();
    FRESULT r = f_mount(&st.fs, "", 1);
    if (r == FR_NO_FILESYSTEM) {
        snprintf(st.info.error, sizeof st.info.error, "no FAT32/exFAT volume");
        set_pub(CARD_UNREADABLE);
        return;
    }
    if (r != FR_OK) {
        snprintf(st.info.error, sizeof st.info.error, "mount failed (%d) %s", (int)r, dev->error());
        set_pub(io_errors ? CARD_ERROR : CARD_UNREADABLE);
        return;
    }
    st.mounted = 1;
    fill_fs_info();
    size_t n;
    char *js = st_read_file(PIN_VOLUME, 16384, &n);
    if (!js) { set_pub(CARD_FOREIGN); return; }
    json_tok_t t[64];
    int nt = json_parse(js, n, t, 64);
    int64_t fmt = 0;
    if (nt <= 0 || json_get_int(js, t, nt, 0, "format", &fmt) || fmt < 1) {
        st_log("sd: volume.json unreadable: treating as foreign");
        free(js);
        set_pub(CARD_FOREIGN);
        return;
    }
    st.info.format = (int)fmt;
    json_get_str(js, t, nt, 0, "volume_id", st.info.volume_id, sizeof st.info.volume_id);
    free(js);
    if (fmt > PIN_FORMAT) {
        st.info.read_only = 1;
        set_pub(CARD_NEWER);
        games_on_mount(0);
        return;
    }
    set_pub(CARD_READY);
    create_layout();                          // missing subdirs are harmless to add
    games_on_mount(1);
    fill_fs_info();
    st.gen++;
}

// ------------------------------------------------------------- jobs ---
static int job_format(void)
{
    // (agent E) on a system card f_mkfs("") formats p2 only (VolToPart pt 2)
    uint64_t sectors = VolToPart[0].pt == 2 ? st.part.count[1] : dev->sectors();
    unmount();
    st_set_busy_text("Formatting...");
    MKFS_PARM opt = { 0 };
    // FAT32 up to 32 GB cards (they report slightly less than 32 GiB), exFAT above
    opt.fmt = sectors <= (32ULL << 30) / 512 + (1ULL << 20) ? FM_FAT32 : FM_EXFAT;
    opt.n_fat = opt.fmt == FM_FAT32 ? 2 : 1;
    size_t wsz = 256 * 1024;
    void *work = malloc(wsz);
    if (!work) return FR_NOT_ENOUGH_CORE;
    st_log("sd: formatting %s, %llu MB", opt.fmt == FM_FAT32 ? "FAT32" : "exFAT",
           (unsigned long long)(sectors / 2048));
    FRESULT r = f_mkfs("", &opt, work, (UINT)wsz);
    if (r != FR_OK && opt.fmt == FM_FAT32) {
        // tiny cards (< ~32 MB) can't hold FAT32
        st_log("sd: FAT32 mkfs failed (%d), trying FAT", (int)r);
        opt.fmt = FM_ANY;
        r = f_mkfs("", &opt, work, (UINT)wsz);
    }
    free(work);
    if (r != FR_OK) { st_log("sd: mkfs failed (%d)", (int)r); return r; }
    st_set_progress(920);
    r = f_mount(&st.fs, "", 1);
    if (r != FR_OK) return r;
    st.mounted = 1;
    f_setlabel("PINSTANT");
    if ((r = create_layout()) != FR_OK) return r;
    st_set_progress(960);
    return write_volume_json("PINSTANT");
}

static int job_adopt(void)
{
    st_set_busy_text("Setting up card...");
    if (!st.mounted) return FR_NOT_ENABLED;
    int r = create_layout();
    if (r != FR_OK) return r;
    st_set_progress(500);
    char lab[24];
    DWORD vsn;
    if (f_getlabel("", lab, &vsn) != FR_OK || !lab[0]) strcpy(lab, "PINSTANT");
    return write_volume_json(lab);
}

static void job_done(int job, int r);

// (agent E) One slice of the inbox install. Its files are written and swapped
// in the order games.c always used (crash recovery unchanged); the card stays
// mounted and usable meanwhile (storage_mounted), only its state reads BUSY
// for the progress UI. Afterwards the registry is rescanned without a remount.
// Units for slice_us; 1 = more to do, else the job's result. L_FS held.
static int install_units(uint32_t slice_us)
{
    if (!st.job_t0) { st.job_t0 = st_ms(); st_set_progress(0); }
    uint64_t now = st_us();
    st.last_hook = st_ms();                   // no busy-hook frame inside a slice: frames run anyway
    return games_install_step(now + slice_us);
}

static void install_finish(int r)
{
    st_log("sd: install job took %llu ms", (unsigned long long)(st_ms() - st.job_t0));
    job_done(J_INSTALL, r);
}

// sd-stall: an install's units on core 0. Timing on the Pi 400 (scratch
// engine, 2.6 MB): units of 50-465 ms (each FatFs file create/close is a run
// of single-sector writes at ~2 ms, spikes to 53 ms) ran inside the
// dashboard's present (pump -> storage_poll, L_FS held), 150-540 ms frames.
// Here a slice is INST_SLICE_US of units (a unit can run over), then
// INST_GAP_US with L_FS free so the foreground's own card calls get in.
// The foreground starts the job and finishes it (job_done: the registry,
// set_pub) in storage_poll; this side only runs units and fills in the
// card's free space at the end.
//
// The foreground comes first (measured, 7.0.1 build: with plain slices the
// dashboard's own card calls - card info, the suspend list, fs_stat/read -
// waited behind units, ~1.4 s per 5 s, 0.6-2.4 fps): a slice ends at the
// next unit boundary once the foreground waits for L_FS, and no slice starts
// until the foreground has gone INST_FG_QUIET_US without waiting for it. A
// unit still runs every INST_STARVE_US so an install always finishes.
#define INST_SLICE_US    4000
#define INST_GAP_US      2000
#define INST_FG_QUIET_US 30000
#define INST_STARVE_US   100000
static uint32_t inst_bg;                      // core 0 runs the units (atomic; set by the first chore pass)
static int inst_fin, inst_res, inst_info;     // L_FS: the units ended (result); fill_fs_info done
static uint64_t inst_next_us, inst_last_us;   // core 0 only

int st_install_yield(void)                    // games_install_step: end this slice now
{
#if !defined(STORAGE_HOST) && !defined(HOST)
    return spin_live && !smp_on_fg_core() && spin_fg_waiting(L_FS);
#else
    return 0;
#endif
}

void storage_chore(void)
{
    if (!__atomic_load_n(&inst_bg, __ATOMIC_ACQUIRE)) __atomic_store_n(&inst_bg, 1, __ATOMIC_RELEASE);
    uint64_t now = st_us();
    if (!storage_installing() || now < inst_next_us) return;
    uint32_t slice = INST_SLICE_US;
#if !defined(STORAGE_HOST) && !defined(HOST)
    if (spin_fg_idle_us(L_FS) < INST_FG_QUIET_US) {   // the foreground is using the card
        if (now - inst_last_us < INST_STARVE_US) return;
        slice = 1;                                    // starving: one unit
    }
#endif
    {
        FS_GUARD;
        if (st.job != J_INSTALL || st.s != S_MOUNTED || inst_fin || migration_active()) return;
        int r = install_units(slice);
        inst_last_us = st_us();
        if (r != 1) {
            if (st.mounted) { fill_fs_info(); inst_info = 1; }
            inst_res = r;
            inst_fin = 1;
        }
    }
    inst_next_us = st_us() + INST_GAP_US;
}

static void install_slice(void)               // the foreground's part (L_FS held)
{
    if (!__atomic_load_n(&inst_bg, __ATOMIC_ACQUIRE)) {   // no chore loop (yet): units here, as before
        int r = install_units(st.slice_us ? st.slice_us : SLICE_DEFAULT_US);
        if (r != 1) install_finish(r);
        return;
    }
    if (!inst_fin) return;                    // core 0 is on it
    inst_fin = 0;
    install_finish(inst_res);
}

static void run_job(void)
{
    int job = st.job;
    st.job_t0 = st_ms();
    st_set_progress(0);
    int r;
    if (job == J_FORMAT) r = job_format();
    else r = job_adopt();
    job_done(job, r);
}

static volatile uint32_t install_n;           // storage_install_last
static volatile int install_r;
int storage_install_last(uint32_t *count) { if (count) *count = install_n; return install_r; }

static void job_done(int job, int r)
{
    if (job == J_INSTALL) { install_r = r; __atomic_add_fetch(&install_n, 1, __ATOMIC_RELEASE); }
    st_set_progress(1000);
    st.job_t0 = 0;
    st.job = J_NONE;
    st.info.busy_text[0] = 0;
    if (r != FR_OK) {
        st_log("sd: job %d failed (%d)", job, r);
        if (!dev->alive()) { unmount(); dev->stop(); st.s = S_NOCARD; st.next_ms = st_ms() + 500; set_pub(CARD_NONE); return; }
    }
    if (job == J_INSTALL && st.mounted) {    // still mounted and READY: no remount
        set_pub(CARD_READY);
        // sd-stall: the installed games as read by the job's last step; a
        // full rescan (every manifest: ~0.5 s) only if that is missing
        if (games_install_publish()) games_on_mount(1);
        if (!inst_info) fill_fs_info();       // (core 0 filled it at the end of its units)
        inst_info = 0;
        st.gen++;
        st.s = S_MOUNTED;
        st.next_ms = st_ms() + 1000;
        return;
    }
    classify();
    if (r != FR_OK && job != J_INSTALL)
        snprintf(st.info.error, sizeof st.info.error, "%s failed (error %d)", job == J_FORMAT ? "Format" : "Setup", r);
    st.s = S_MOUNTED;
    st.next_ms = st_ms() + 1000;
}

static int start_job(int job)
{
    if (migration_active()) return -1;
    if (st.job || st.s != S_MOUNTED) return -1;
    if (job == J_ADOPT && st.pub != CARD_FOREIGN) return -1;
    if (job == J_FORMAT && !(st.pub == CARD_UNREADABLE || st.pub == CARD_FOREIGN ||
                             st.pub == CARD_READY || st.pub == CARD_NEWER || st.pub == CARD_ERROR)) return -1;
    if (job == J_INSTALL && st.pub != CARD_READY) return -1;
    st.job = job;
    st.progress = 0;
    st.info.busy_text[0] = 0;
    set_pub(CARD_BUSY);
    return 0;
}

int storage_format_async(void) { return start_job(J_FORMAT); }

// (agent E, sdtest.c) Raw work on the whole card (a new partition table):
// unmount "0:" and keep it unmounted; storage_card_reprobe() then probes the
// card again as if it had just been inserted.
int storage_card_release(void)
{
    if (st.job || st.s != S_MOUNTED) return -1;
    if (!storage_write_flush(5000)) return -1;
    unmount();
    st.info.busy_text[0] = 0;
    set_pub(CARD_BUSY);
    st.s = S_FAILED;                           // no "alive?" check meanwhile; reprobe ends it
    st.next_ms = ~0ULL;
    return 0;
}
void storage_card_reprobe(void)
{
    if (dev && dev->sectors() && !storage_write_flush(5000)) {
        st_log("sd: reprobe refused: queued writes did not become durable");
        return;
    }
    sdq_drop();
    unmount();
    dev->stop();
    memset(&st.part, 0, sizeof st.part);
    memset(&st.info, 0, sizeof st.info);
    st.probed = 0;
    st.fails = 0;
    st.s = S_NOCARD;
    st.next_ms = st_ms();
    set_pub(CARD_NONE);
}
int storage_adopt_async(void) { return start_job(J_ADOPT); }
int games_install_inbox_async(void) { return start_job(J_INSTALL); }

// ------------------------------------------------------------ polling ---
void storage_init(void)
{
    sdq_drop();
    memset(&st, 0, sizeof st);
    st.s = S_NOCARD;
    st.pub = CARD_NONE;
    st.next_ms = st_ms() + 200;
    st.gen = 1;
    if (sdmigrate_kernel_init) sdmigrate_kernel_init();
}
int storage_migration_available(void) { return !st.job && st.s == S_MOUNTED; }

// (agent E) the longest storage_poll per kind, to find what a frame pays for
enum { PK_PROBE, PK_MOUNT, PK_CHECK, PK_JOB };
static void poll_timed(int k, uint64_t t0)
{
    uint64_t t = st_us();
    uint32_t us = (uint32_t)(t - t0);
    if (us > st.pmax_us[k]) st.pmax_us[k] = us;
    if (t - st.pmax_t < 20000000ULL) return;
    st.pmax_t = t;
    uint32_t w = 0;
    for (int i = 0; i < 4; i++) if (st.pmax_us[i] > w) w = st.pmax_us[i];
    if (w > 4000)
        st_log("sd: poll max us probe %u mount %u check %u job %u", st.pmax_us[0], st.pmax_us[1], st.pmax_us[2], st.pmax_us[3]);
    memset(st.pmax_us, 0, sizeof st.pmax_us);
}

void storage_poll(void)
{
    // sd-stall: never wait for the card lock here (the frame pump calls this
    // inside every present): another core holding it is doing card work, and
    // this poll's own work can wait a frame.
    FS_TRY_GUARD(fs_ok);
    if (!fs_ok) return;
    if (st.in_poll || st.in_hook) return;     // re-entered from the busy hook
    st.in_poll = 1;
    sdq_service(0);
    if (migration_active()) {
        sdmigrate_poll();
        st.in_poll = 0;
        return;
    }
    uint64_t now = st_ms(), t0 = st_us();
    int kind = PK_CHECK;
    switch (st.s) {
    case S_NOCARD:
    case S_FAILED:
        if (now < st.next_ms) break;
        dev->probe_start();
        st.s = S_PROBING;
        /* fall through: first step right away (no card = ~1 ms) */
    case S_PROBING: {
        kind = PK_PROBE;
        int r = dev->probe_step();
        if (r == EMMC2_BUSY) {
            if (st.pub == CARD_NONE) { st.info.busy_text[0] = 0; set_pub(CARD_BUSY); st_set_busy_text("Reading card..."); }
            break;
        }
        if (r == EMMC2_NOCARD) {
            st.fails = 0;
            st.probed = 1;
            memset(&st.part, 0, sizeof st.part);
            st.s = S_NOCARD;
            st.next_ms = now + 1000;
            if (st.pub != CARD_NONE) { memset(&st.info, 0, sizeof st.info); set_pub(CARD_NONE); }
            break;
        }
        if (r == EMMC2_FAIL) {
            st_log("sd: init failed: %s", dev->error());
            st.s = S_FAILED;
            st.next_ms = now + (st.fails < 3 ? 300 : 3000);
            if (st.fails >= 2) st.probed = 1;
            if (++st.fails >= 3 && st.pub != CARD_ERROR) {
                memset(&st.info, 0, sizeof st.info);
                snprintf(st.info.error, sizeof st.info.error, "card init failed: %s", dev->error());
                set_pub(CARD_ERROR);
            }
            break;
        }
        st.fails = 0;
        st_log("sd: %s, %llu MB", dev->desc(), (unsigned long long)(dev->sectors() / 2048));
        io_errors = 0;
        kind = PK_MOUNT;
        classify();
        st.probed = 1;
        st.s = S_MOUNTED;
        st.next_ms = st_ms() + 1000;
        break;
    }
    case S_MOUNTED:
        if (st.job) { kind = PK_JOB; if (st.job == J_INSTALL) install_slice(); else run_job(); break; }
        if (now < st.next_ms) break;
        st.next_ms = now + 1000;
        if (!dev->alive()) {
            st_log("sd: card removed");
            sdq_drop();
            unmount();
            memset(&st.part, 0, sizeof st.part);
            dev->stop();
            memset(&st.info, 0, sizeof st.info);
            st.s = S_NOCARD;
            st.next_ms = now + 500;
            set_pub(CARD_NONE);
        }
        break;
    }
    poll_timed(kind, t0);
    st.in_poll = 0;
}

// Called by games_launch etc.: is the card mounted and readable right now?
// (agent E) a sliced install keeps the card mounted, readable and writable:
// programs keep running (and saving) meanwhile.
int storage_installing(void) { return ST_LOAD(st.job) == J_INSTALL && ST_LOAD(st.s) == S_MOUNTED; }
int storage_mounted(void)                  // (lock-free like storage_state)
{
    card_state_t p = ST_LOAD(st.pub);
    return !migration_active() && ST_LOAD(st.mounted) && (p == CARD_READY || p == CARD_NEWER || storage_installing());
}

int storage_fs_mounted(void) { return !migration_active() && st.mounted && (st.pub != CARD_BUSY || storage_installing()); }

int storage_writable(void) { return !migration_active() && st.mounted && (st.pub == CARD_READY || storage_installing()); }

