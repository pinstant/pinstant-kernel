#if defined(__aarch64__) || defined(SMP_GUARD_HOST)
#include "subsystem_guard.h"
#else
#define FS_GUARD ((void)0)
#define FS_TRY_GUARD(ok) int ok = 1
#endif
// sysdrive.c - system drive (USB key, PINSTANTSYS) as FatFs drive "1:".
// See sysdrive.h and PLATFORM_PLAN.md 3a. Always built (FatFs + the
// USB mass-storage driver).
// GPL-2.0-or-later (this project).

#include <stdio.h>
#include <string.h>
#include "sysdrive.h"
#include "usbmsc.h"
#include "kernel.h"
#include "dbg.h"
#include "storage_int.h"
#include "../fatfs/diskio.h"
#include "storage.h"
#include "cardguard.h"
static struct cardguard system_guard;
/* Kernel overlay owner can display a persistent reinsert/power-off notice.
 * 0 restored, 1 missing, 2 a different card was rejected. */
void sysdrive_card_notice(int state) __attribute__((weak));
static int system_card_state;
int sysdrive_system_card_state(void) {
    FS_GUARD; return system_card_state; }
static void card_notice(int state)
{
    if (system_card_state == state) return; /* initial boot has no overlay yet */
    system_card_state = state;
    if (sysdrive_card_notice) sysdrive_card_notice(state);
}
#include "sdpart.h"           // single SD layout: "1:" on the card's p1
extern int storage_write_flush(uint32_t stall_ms) __attribute__((weak));
extern int storage_write_pending(void) __attribute__((weak));

static struct {
    int unit;                  // usbmsc unit behind drive 1, -1 = none
    int verified;              // label checked: PINSTANTSYS (writes allowed)
    int on_sd;                 // "1:" is the SD card's partition 1 (single layout), not a USB unit
    int pref;                  // SDPART_SYS_*: where "1:" may come from (sysdrive_set_boot_mode)
    int mounted;
    uint32_t seen_msc_gen;
    uint32_t rejected[USBMSC_MAX];   // hc gen of units already checked and not ours (+1)
    uint32_t gen;
    FATFS fs;
} sd = { .unit = -1 };

// sd-stall: single words that change only under L_FS, read every frame by
// the pump (sysboot_frame): no lock, so a present never waits behind card
// work another core does with it held.
int sysdrive_mounted(void) { return __atomic_load_n(&sd.mounted, __ATOMIC_ACQUIRE); }
uint32_t sysdrive_generation(void) { return __atomic_load_n(&sd.gen, __ATOMIC_ACQUIRE); }

// ---------------------------------------------------------------- diskio ---
int sysdrive_disk_status(void)
{
    FS_GUARD;
    if (sd.unit < 0 || usbmsc_state(sd.unit) != MSC_READY) return STA_NOINIT;
    return sd.verified ? 0 : STA_PROTECT;          // read-only until the label matched
}

// Sequential read-ahead. FatFs reads at most one cluster per disk_read
// (4 KB on a stock 4 GB key), and each READ(10) round trip costs about as
// much as 64 KB of data, so a file read ran at ~1 MB/s. When a read follows
// on from the previous one, fetch RA_SECT sectors and serve the next reads
// from memory. Writes that overlap the window drop it.
#define RA_SECT 128
static uint8_t ra_buf[RA_SECT * 512] __attribute__((aligned(64)));
static uint64_t ra_lba, ra_next = ~0ULL;
static uint32_t ra_n, ra_gen = ~0u;
static int ra_unit = -1;

static void ra_drop(void) { ra_n = 0; }

// Sector cache. USB mass storage runs one command at a time, and this key
// takes ~1.7 s to answer some WRITEs, so a read that has to go to the key
// while a queued write is in flight waits that long (a 1.7 s f_stat frame).
// Small reads and writes (FAT, directory and other metadata: n <= RC_SMALL)
// are kept here, so FatFs's metadata reads come from RAM. Every write goes
// through sysdrive_disk_write, which updates the lines it touches, so the
// cache always holds the newest data. 2-way, 8192 sectors (4 MB) at the
// fixed address PLATFORM_PLAN.md 1a gives it.
#define RC_SETS  4096
#define RC_WAYS  2
#define RC_SMALL 8
#ifndef RC_DATA_ADDR                           // (host tests use their own buffer)
#define RC_DATA_ADDR 0x12800000UL
#endif
#define rc_data ((uint8_t (*)[512])RC_DATA_ADDR)
static uint64_t rc_tag[RC_SETS * RC_WAYS];     // lba + 1, 0 = empty
static uint8_t rc_mru[RC_SETS];                // way used last in each set
static int rc_unit = -1;
static uint32_t rc_gen;
static uint32_t rc_hits, rc_misses;
static uint32_t st_miss_ms, st_miss_max, st_miss_slow, st_wr_max, st_wr_slow;   // sysdrive_io_stats
static uint32_t st_behind, st_behind_ms_max, st_held;   // reads that waited for a write; writes held back
static uint64_t rd_last;                       // cntpct of the last read (writes keep out of its way)

static void rc_reset(void) { memset(rc_tag, 0, sizeof rc_tag); }

static void rc_check_dev(void)
{
    if (rc_unit != sd.unit || rc_gen != usbmsc_generation()) { rc_reset(); rc_unit = sd.unit; rc_gen = usbmsc_generation(); }
}

static int rc_find(uint64_t lba)
{
    uint32_t s = (uint32_t)(lba % RC_SETS);
    for (int w = 0; w < RC_WAYS; w++)
        if (rc_tag[s * RC_WAYS + w] == lba + 1) { rc_mru[s] = (uint8_t)w; return (int)(s * RC_WAYS + w); }
    return -1;
}

// Newest data for one sector: update its line, or take a line when insert.
static void rc_put(uint64_t lba, const uint8_t *d, int insert)
{
    int i = rc_find(lba);
    if (i < 0) {
        if (!insert) return;
        uint32_t s = (uint32_t)(lba % RC_SETS);
        int w = rc_mru[s] ^ 1;                     // the way not used last
        i = (int)(s * RC_WAYS + w);
        rc_tag[i] = lba + 1;
        rc_mru[s] = (uint8_t)w;
    }
    memcpy(rc_data[i], d, 512);
}

static void rc_drop(uint64_t lba, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++) { int i = rc_find(lba + k); if (i >= 0) rc_tag[i] = 0; }
}

static int wq_has(uint64_t lba);
static int wq_overlay(uint8_t *buf, uint64_t lba, uint32_t n, int need_all);
static int dev_read(uint8_t *buf, uint64_t lba, uint32_t n);
static int wq_in_flight_now(void);

// Every sector either still queued or cached: no key access at all.
static int mem_read(uint8_t *buf, uint64_t lba, uint32_t n)
{
    for (uint32_t k = 0; k < n; k++)
        if (!wq_has(lba + k) && rc_find(lba + k) < 0) return 0;
    for (uint32_t k = 0; k < n; k++) {
        if (wq_overlay(buf + (size_t)k * 512, lba + k, 1, 1)) continue;   // queued: newest
        memcpy(buf + (size_t)k * 512, rc_data[rc_find(lba + k)], 512);
    }
    return 1;
}

int sysdrive_disk_read(uint8_t *buf, uint64_t lba, uint32_t n)
{
    FS_GUARD;
    if (sd.unit < 0) return RES_NOTRDY;
    st_busy_tick();
    rc_check_dev();
    // Only a read that goes to the key holds writes back (RD_QUIET_MS): a
    // hit never waits for one, and an upload's own FatFs lookups (FAT,
    // directory: hits) held its writes for 5 s at a time (0.13 MB/s puts).
    if (mem_read(buf, lba, n)) { rc_hits++; return RES_OK; }   // queued or cached: no wait for the key
    rd_last = read_cntpct();
    rc_misses++;
    uint64_t t0 = read_cntpct();
    int behind = wq_in_flight_now();
    int r = dev_read(buf, lba, n);
    uint32_t ms = (uint32_t)((read_cntpct() - t0) * 1000 / read_cntfrq());
    rd_last = read_cntpct();
    if (behind) { st_behind++; if (ms > st_behind_ms_max) st_behind_ms_max = ms; }
    st_miss_ms += ms;
    if (ms > st_miss_max) st_miss_max = ms;
    if (ms > 100) st_miss_slow++;
    if (r == RES_OK) {
        wq_overlay(buf, lba, n, 0);                          // newer data still queued wins
        if (n <= RC_SMALL)
            for (uint32_t k = 0; k < n; k++) rc_put(lba + k, buf + (size_t)k * 512, 1);
    }
    return r;
}

void sysdrive_cache_stats(uint32_t *hits, uint32_t *misses) {
    FS_GUARD; if (hits) *hits = rc_hits; if (misses) *misses = rc_misses; }

void sysdrive_io_stats(struct sysdrive_io_stats *s)
{
    FS_GUARD;
    s->hits = rc_hits; s->misses = rc_misses;
    s->miss_ms_total = st_miss_ms; s->miss_ms_max = st_miss_max; s->miss_slow = st_miss_slow;
    s->write_ms_max = st_wr_max; s->writes_slow = st_wr_slow;
    s->pending = (uint32_t)sysdrive_write_pending();
    s->behind_write = st_behind; s->behind_ms_max = st_behind_ms_max; s->writes_held = st_held;
}

static int dev_read(uint8_t *buf, uint64_t lba, uint32_t n)
{
    if (ra_unit != sd.unit || ra_gen != usbmsc_generation()) { ra_drop(); ra_unit = sd.unit; ra_gen = usbmsc_generation(); ra_next = ~0ULL; }
    int seq = lba == ra_next;
    ra_next = lba + n;
    if (ra_n && lba >= ra_lba && lba + n <= ra_lba + ra_n) {          // hit
        memcpy(buf, ra_buf + (lba - ra_lba) * 512, (size_t)n * 512);
        return RES_OK;
    }
    if (!seq || n >= RA_SECT) {                                          // random, or big enough already
        return usbmsc_read(sd.unit, lba, n, buf) ? RES_ERROR : RES_OK;
    }
    uint64_t total = usbmsc_sectors(sd.unit);
    uint32_t c = RA_SECT;
    if (total && lba + c > total) c = (uint32_t)(total - lba);
    if (c < n) c = n;
    ra_drop();
    if (usbmsc_read(sd.unit, lba, c, ra_buf)) return RES_ERROR;
    ra_lba = lba;
    ra_n = c;
    memcpy(buf, ra_buf, (size_t)n * 512);
    return RES_OK;
}

// ------------------------------------------------------- write queue ---
// Writes never wait for the key. A USB key can take seconds to accept a
// write (1.7 s for the first write to a block after power-up on the stock
// Transcend key); written synchronously that stalled the dashboard and
// games. disk_write copies the sectors into a RAM queue and returns; the
// frame loop (sysdrive_kernel_frame) drains it with usbmsc_write_start/poll,
// one WRITE(10) of up to 128 sectors in flight, without spinning on the key.
// Reads see queued data first.
//
// Ordering: every CTRL_SYNC (f_sync, f_close, f_rename ...) starts a new
// epoch, and epochs reach the key strictly in order, never merged into one
// command. So "write the temp file, sync, rename" still lands the file data
// before the rename, as with synchronous writes. A sector written again in
// the same epoch is updated in place; written again in a later epoch it gets
// a new slot (the old version is still written first).
//
// Durability: data is on the key once the queue drains (normally well under
// a second; sysdrive_flush waits for it). pi_reboot flushes first. A power
// cut loses what is still queued, as it would lose a write in progress.
#define WQ_SLOTS   16384                       // 8 MB of sectors
#define WQ_BUCKETS 4096
#define WQ_NONE    0xffffffffu
// The 8 MB of sector data sit outside the kernel image (which must end below
// the pak at 256 MB), at the range PLATFORM_PLAN.md 1a assigns them:
// 0x1200_0000 + 8 MB, just above the pak's 32 MB. Cached write-back RAM.
#ifndef WQ_DATA_ADDR                           // (host tests use their own buffer)
#define WQ_DATA_ADDR 0x12000000UL
#endif
#define wq_data ((uint8_t (*)[512])WQ_DATA_ADDR)
static uint64_t wq_lba[WQ_SLOTS];
static uint32_t wq_ep[WQ_SLOTS];               // epoch of the slot
static uint32_t wq_next[WQ_SLOTS];             // hash chain (newest version of each lba only)
static uint8_t  wq_indexed[WQ_SLOTS];
static uint32_t wq_bucket[WQ_BUCKETS];
static uint32_t wq_tail, wq_count;             // tail = oldest slot
static uint32_t wq_epoch;
static uint32_t wq_fly;                        // slots from the tail in flight (0 = none)
static uint64_t wq_fly_t0;
static uint32_t wq_max, wq_lost;
static int wq_unit = -1;
static int wq_inited;

static void wq_reset(void)
{
    for (int i = 0; i < WQ_BUCKETS; i++) wq_bucket[i] = WQ_NONE;
    memset(wq_indexed, 0, sizeof wq_indexed);
    wq_tail = wq_count = wq_fly = 0;
    wq_inited = 1;
}

static uint32_t wq_find(uint64_t lba)
{
    for (uint32_t s = wq_bucket[lba % WQ_BUCKETS]; s != WQ_NONE; s = wq_next[s])
        if (wq_lba[s] == lba) return s;
    return WQ_NONE;
}

static int wq_has(uint64_t lba) { return wq_count && wq_find(lba) != WQ_NONE; }

static void wq_unlink(uint32_t slot)
{
    if (!wq_indexed[slot]) return;
    uint32_t *pp = &wq_bucket[wq_lba[slot] % WQ_BUCKETS];
    while (*pp != WQ_NONE && *pp != slot) pp = &wq_next[*pp];
    if (*pp == slot) *pp = wq_next[slot];
    wq_indexed[slot] = 0;
}

static int wq_in_flight(uint32_t slot)
{
    return wq_fly && (slot + WQ_SLOTS - wq_tail) % WQ_SLOTS < wq_fly;
}

// Copy queued sectors of [lba, lba+n) into buf. need_all: only if every
// sector is queued (returns 1 then, else 0 and buf untouched).
static int wq_overlay(uint8_t *buf, uint64_t lba, uint32_t n, int need_all)
{
    if (!wq_count) return 0;
    if (need_all) {
        for (uint32_t i = 0; i < n; i++) if (wq_find(lba + i) == WQ_NONE) return 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = wq_find(lba + i);
        if (s != WQ_NONE) memcpy(buf + (size_t)i * 512, wq_data[s], 512);
    }
    return 1;
}

static void wq_log_slow(uint64_t lba, uint32_t n, uint64_t ms, const char *how)
{
    if (ms > st_wr_max) st_wr_max = (uint32_t)ms;
    if (ms <= 50) return;
    st_wr_slow++;
    char b[96];
    snprintf(b, sizeof b, "sys: slow write lba %llu x%u: %llu ms (%s)", (unsigned long long)lba, (unsigned)n,
             (unsigned long long)ms, how);
    dbg_log(b);
}

// The command in flight finished (r = 0 ok, < 0 failed): retry a failed
// one synchronously, then retire its slots.
static void wq_retire(int r)
{
    uint64_t lba = wq_lba[wq_tail];
    uint32_t n = wq_fly;
    wq_log_slow(lba, n, (read_cntpct() - wq_fly_t0) * 1000 / read_cntfrq(), "queued");
    if (r) {
        int w = sd.unit >= 0 ? usbmsc_write(sd.unit, lba, n, wq_data[wq_tail]) : -1;
        if (w) {
            wq_lost += n;
            char b[80];
            snprintf(b, sizeof b, "sys: write lba %llu x%u LOST (%d/%d)", (unsigned long long)lba, (unsigned)n, r, w);
            dbg_log(b);
            rc_drop(lba, n);                              // reads should see what the key really has
        }
    }
    if (ra_n && lba < ra_lba + ra_n && lba + n > ra_lba) ra_drop();   // it may hold what the key had before
    for (uint32_t i = 0; i < n; i++) {
        wq_unlink(wq_tail);
        wq_tail = (wq_tail + 1) % WQ_SLOTS;
        wq_count--;
    }
    wq_fly = 0;
}

// Reads first. USB mass storage runs one command at a time and a WRITE
// cannot be split or cancelled once sent, so a read that misses the cache
// while a write is in flight waits for the key to finish it (1.7 s for the
// first write to a block after power-up: a 4 KB firmware read stalled a
// boot frame 1.66 s). So no new write starts while reads are going on:
// not within RD_QUIET_MS of the last read, and not in the first
// BOOT_HOLD_MS after the drive mounts (boot reads the Wi-Fi firmware and
// the shell from it). Queued data still reads back from RAM, and holding
// is bounded: past WQ_MAX_HOLD_MS one command goes anyway, as does every
// write while the queue is over half full or a flush is waiting (force).
#define RD_QUIET_MS    250
#define BOOT_HOLD_MS   15000
#define WQ_MAX_HOLD_MS 5000
// A bulk backlog (an upload, a copy: 512 KB or more queued) is held at most
// WQ_BULK_HOLD_MS while reads go on, so it keeps moving (one command, at
// most 64 KB, then reads again) instead of one command per 5 s.
#define WQ_BULK        1024
#define WQ_BULK_HOLD_MS 100
static uint64_t wq_since;                      // cntpct the queue last started a write or became non-empty
static uint64_t sd_mount_t;

static int wq_prefer_writes;                   // sysdrive_prefer_writes: a promotion copying the kernel
void sysdrive_prefer_writes(int on) {
    FS_GUARD; wq_prefer_writes = on; }

static int wq_may_start(void)
{
    uint64_t now = read_cntpct(), f = read_cntfrq();
    if (wq_count > WQ_SLOTS / 2 || wq_prefer_writes) return 1;
    if (sd_mount_t && now - sd_mount_t < f * BOOT_HOLD_MS / 1000) return 0;
    if (now - wq_since >= f * WQ_MAX_HOLD_MS / 1000) return 1;
    if (wq_count >= WQ_BULK && now - wq_since >= f * WQ_BULK_HOLD_MS / 1000) return 1;
    return now - rd_last >= f * RD_QUIET_MS / 1000;
}

// Move the queue along without blocking. Returns 1 while a write is in
// flight. force: start the next write even while reads are going on.
static int wq_pump(int force)
{
    if (wq_fly) {
        int r = usbmsc_write_poll(wq_unit);
        if (r == 1) return 1;
        wq_retire(r);
    }
    if (!wq_count || sd.unit < 0 || sd.unit != wq_unit) return 0;
    if (!force && !wq_may_start()) { st_held++; return 0; }
    wq_since = read_cntpct();
    // one run of consecutive sectors from the tail: same epoch, no ring wrap
    uint32_t s = wq_tail, n = 1;
    while (n < wq_count && n < USBMSC_ASYNC_MAX && s + n < WQ_SLOTS &&
           wq_lba[s + n] == wq_lba[s] + n && wq_ep[s + n] == wq_ep[s]) n++;
    wq_fly_t0 = read_cntpct();
    wq_fly = n;
    if (usbmsc_write_start(wq_unit, wq_lba[s], n, wq_data[s])) {   // could not start: write it now
        wq_retire(-1);
        return 0;
    }
    return 1;
}

static void wq_drop_all(const char *why)
{
    if (wq_count) {
        char b[80];
        snprintf(b, sizeof b, "sys: %u queued sector(s) LOST: %s", (unsigned)wq_count, why);
        dbg_log(b);
        wq_lost += wq_count;
    }
    wq_reset();
    rc_reset();
}

int sysdrive_disk_write(const uint8_t *buf, uint64_t lba, uint32_t n)
{
    FS_GUARD;
    if (sd.unit < 0) return RES_NOTRDY;
    if (!sd.verified) return RES_WRPRT;
    st_busy_tick();
    if (!wq_inited) wq_reset();
    if (wq_unit != sd.unit) { if (wq_count) wq_drop_all("drive changed"); wq_unit = sd.unit; }
    if (ra_n && lba < ra_lba + ra_n && lba + n > ra_lba) ra_drop();
    rc_check_dev();
    for (uint32_t i = 0; i < n; i++, buf += 512) {
        uint64_t l = lba + i;
        rc_put(l, buf, n <= RC_SMALL);                    // cached lines stay newest; small writes join

        uint32_t old = wq_find(l);
        if (old != WQ_NONE && wq_ep[old] == wq_epoch && !wq_in_flight(old)) {   // same epoch: in place
            memcpy(wq_data[old], buf, 512);
            continue;
        }
        if (wq_count == WQ_SLOTS) {                       // full: wait for the key (rare: 8 MB)
            uint64_t t0 = read_cntpct();
            while (wq_count == WQ_SLOTS) wq_pump(1);
            wq_log_slow(l, 1, (read_cntpct() - t0) * 1000 / read_cntfrq(), "queue full");
            old = wq_find(l);                             // may have been retired meanwhile
        }
        if (!wq_count && !wq_fly) wq_since = read_cntpct();
        uint32_t s = (wq_tail + wq_count) % WQ_SLOTS;
        memcpy(wq_data[s], buf, 512);
        wq_lba[s] = l;
        wq_ep[s] = wq_epoch;
        if (old != WQ_NONE) wq_unlink(old);
        wq_next[s] = wq_bucket[l % WQ_BUCKETS];
        wq_bucket[l % WQ_BUCKETS] = s;
        wq_indexed[s] = 1;
        wq_count++;
    }
    if (wq_count > wq_max) wq_max = wq_count;
    // No command starts from here: sysdrive_kernel_frame starts them once a
    // frame. Started at once, a write was in flight when the same FatFs call
    // (or the same promotion step / upload chunk) read a sector that missed
    // the cache, and that read waited for the key: 1.6 s on this key (seen
    // 2026-12-06: promotion steps of 1.6 s, "net 1650" pumps during puts).
    return RES_OK;
}

// Wait until everything queued is on the key. A slow key is waited for as
// long as it keeps finishing writes: this gives up only when no write
// completes for stall_ms (or after 10 minutes in all), feeding the watchdog
// meanwhile. Rebooting with the tail of a just-deployed kernel8.img still
// queued left a corrupt kernel on the key (a 1.7 s-per-write key emptied
// only part of the queue in the old fixed 8 s). 1 = empty.
#define FLUSH_CAP_MS 600000
// The last thing before the final flush of a stop: the volume is taken away
// from FatFs, so nothing on any core can queue another write between the
// flush and the reset (a write that would never reach the key and could
// leave the FAT half updated). FatFs's unmount writes nothing itself (its
// writes are complete when each call returns); it waits for a call that is
// in progress on another core (FF_SMP_GUARD), then later calls fail with
// FR_NOT_ENABLED. There is no way back but a restart.
void sysdrive_freeze(void) { f_mount(0, SYS_DRV, 0); }

int sysdrive_flush(uint32_t stall_ms)
{
    FS_GUARD;
    if (sd.on_sd && storage_write_flush) return storage_write_flush(stall_ms);
    if (!wq_count && !wq_fly) return 1;
    uint64_t d = deadline_ms(stall_ms), cap = deadline_ms(FLUSH_CAP_MS);
    uint64_t t0 = read_cntpct();
    uint32_t n0 = wq_count, last = wq_count;
    while ((wq_count || wq_fly) && !expired(d) && !expired(cap)) {
#ifdef BOOT_WATCHDOG
        pi_watchdog_arm(15 << 16);
#endif
        wq_pump(1);
        if (wq_count != last) { last = wq_count; d = deadline_ms(stall_ms); }   // progress
    }
    char b[96];
    snprintf(b, sizeof b, "sys: flushed %u sector(s) in %llu ms%s", (unsigned)(n0 - wq_count),
             (unsigned long long)((read_cntpct() - t0) * 1000 / read_cntfrq()), wq_count ? " (GAVE UP: key stalled)" : "");
    dbg_log(b);
    return wq_count == 0;
}

int sysdrive_write_pending(void)          // (lock-free, as sysdrive_mounted)
{
    if (__atomic_load_n(&sd.on_sd, __ATOMIC_ACQUIRE) && storage_write_pending) return storage_write_pending();
    return (int)__atomic_load_n(&wq_count, __ATOMIC_ACQUIRE);
}
uint32_t sysdrive_write_lost(void) {
    FS_GUARD; return wq_lost; }
static int wq_in_flight_now(void) { return wq_fly != 0; }

int sysdrive_disk_ioctl(uint8_t cmd, void *buf)
{
    FS_GUARD;
    if (sd.unit < 0 || usbmsc_state(sd.unit) != MSC_READY) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC: wq_epoch++; return RES_OK;     // ordering barrier (see the write queue)
    case GET_SECTOR_COUNT: *(LBA_t *)buf = (LBA_t)usbmsc_sectors(sd.unit); return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buf = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)buf = 128; return RES_OK;
    }
    return RES_PARERR;
}

// ----------------------------------------------------------------- mount ---
static void list_dir(const char *path, int max)
{
    DIR d;
    FILINFO fi;
    char b[100];
    if (f_opendir(&d, path) != FR_OK) { snprintf(b, sizeof b, "sys: ls %s: not found", path); dbg_log(b); return; }
    int n = 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (n < max) {
            snprintf(b, sizeof b, "sys: %s/%s%s %llu", path, fi.fname, (fi.fattrib & AM_DIR) ? "/" : "",
                     (unsigned long long)fi.fsize);
            dbg_log(b);
        }
        n++;
    }
    f_closedir(&d);
    snprintf(b, sizeof b, "sys: %s: %d entries", path, n);
    dbg_log(b);
}

static void unmount(void)
{
    if (wq_count) wq_drop_all("system drive went away");
    if (sd.mounted || sd.unit >= 0) f_mount(0, SYS_DRV, 0);
    if (sd.mounted) { dbg_log("sys: system drive unmounted"); sd.gen++; }
    sd.mounted = 0;
    sd.verified = 0;
    sd.unit = -1;
    sd.on_sd = 0;
}

#ifdef SYSDRIVE_SELFTEST
// -DSYSDRIVE_SELFTEST: prove writes work (create, read back, delete a file under
// system/) and measure the read speed on os/current/kernel8.img.
static void self_test(void)
{
    static const char path[] = SYS_DRV "system/.selftest.tmp";
    char data[600], back[600], b[100];
    for (int i = 0; i < (int)sizeof data; i++) data[i] = (char)('A' + (i * 7) % 26);
    FIL f;
    UINT n = 0;
    FRESULT r = f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE);
    if (r == FR_OK) { r = f_write(&f, data, sizeof data, &n); FRESULT c = f_close(&f); if (r == FR_OK) r = c; }
    int ok = r == FR_OK && n == sizeof data;
    if (ok && f_open(&f, path, FA_READ) == FR_OK) {
        n = 0;
        f_read(&f, back, sizeof back, &n);
        f_close(&f);
        ok = n == sizeof back && !memcmp(data, back, sizeof data);
    } else ok = 0;
    FRESULT d = f_unlink(path);
    snprintf(b, sizeof b, "sys: write test %s (FatFs %d, %u bytes back, delete %d)", ok ? "OK" : "FAILED", (int)r, (unsigned)n, (int)d);
    dbg_log(b);
    if (f_open(&f, SYS_DRV "os/current/kernel8.img", FA_READ) == FR_OK) {
        static uint8_t buf[256 * 1024];
        uint64_t t0 = read_cntpct(), tot = 0;
        for (;;) { UINT br = 0; if (f_read(&f, buf, sizeof buf, &br) != FR_OK || !br) break; tot += br; }
        f_close(&f);
        uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
        snprintf(b, sizeof b, "sys: read os/current/kernel8.img %llu KB in %llu ms = %llu KB/s", (unsigned long long)(tot >> 10),
                 (unsigned long long)(us / 1000), (unsigned long long)(us ? tot * 1000000ULL / us / 1024 : 0));
        dbg_log(b);
    }
}
#endif

// Is the mounted "1:" labelled PINSTANTSYS? (FAT pads labels with spaces.)
static int label_ok(char lab[24])
{
    DWORD vsn = 0;
    lab[0] = 0;
    f_getlabel(SYS_DRV, lab, &vsn);
    for (int i = (int)strlen(lab) - 1; i >= 0 && lab[i] == ' '; i--) lab[i] = 0;
    for (int i = 0; ; i++) {                        // case-insensitive compare
        char a = lab[i], c = SYS_LABEL[i];
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (a != c) return 0;
        if (!a) return 1;
    }
}

static void mounted_ok(const char *what, uint64_t sectors)
{
    char b[100];
    sd.verified = 1;
    sd.mounted = 1;
    sd_mount_t = read_cntpct();
    sd.gen++;
    static const char *fst[] = { "-", "FAT12", "FAT16", "FAT32", "exFAT" };
    DWORD fre = 0;
    FATFS *fsp;
    unsigned long long freemb = 0;
    if (f_getfree(SYS_DRV, &fre, &fsp) == FR_OK) freemb = (unsigned long long)fre * fsp->csize / 2048;
    snprintf(b, sizeof b, "sys: mounted %s (%s) %s, %llu MB, %llu MB free", SYS_DRV, what, fst[sd.fs.fs_type <= 4 ? sd.fs.fs_type : 0],
             (unsigned long long)(sectors >> 11), freemb);
    dbg_log(b);
    dbg_pin(5, b);
    list_dir(SYS_DRV, 16);
    list_dir(SYS_DRV "system", 16);
    list_dir(SYS_DRV "os", 8);
#ifdef SYSDRIVE_SELFTEST
    self_test();                                    // write/read-back/delete + read speed (costs boot time)
#endif
}

// Try unit u: mount read-only-ish (STA_PROTECT), check the label.
static int try_unit(int u)
{
    sd.unit = u;
    sd.verified = 0;
    VolToPart[1].pd = SDPART_PD_USB;
    VolToPart[1].pt = 0;
    FRESULT r = f_mount(&sd.fs, SYS_DRV, 1);
    char b[100];
    if (r != FR_OK) {
        snprintf(b, sizeof b, "sys: unit %d (%s): no FAT volume (%d)", u, usbmsc_desc(u), (int)r);
        dbg_log(b);
        f_mount(0, SYS_DRV, 0);
        sd.unit = -1;
        return -1;
    }
    char lab[24];
    int ok = label_ok(lab);
    snprintf(b, sizeof b, "sys: unit %d label \"%s\" %s", u, lab, ok ? "= system drive" : "(not ours, ignored)");
    dbg_log(b);
    if (!ok) { f_mount(0, SYS_DRV, 0); sd.unit = -1; return -1; }
    mounted_ok(usbmsc_desc(u), usbmsc_sectors(u));
    return 0;
}

// (single SD layout, docs/single-drive.md) "1:" = the SD card's partition 1
// through storage.c's physical drive SDPART_PD_SDSYS. Writes are synchronous
// (EMMC2 PIO): none of the key's cache and write queue below applies.
static int sd_tried_gen = -1;
static int try_sd(void)
{
    sd_tried_gen = (int)storage_generation();
    VolToPart[1].pd = SDPART_PD_SDSYS;
    VolToPart[1].pt = 1;
    FRESULT r = f_mount(&sd.fs, SYS_DRV, 1);
    char b[100];
    char lab[24] = "";
    int ok = r == FR_OK && label_ok(lab);
    if (ok) {
        uint8_t cid[16]; DWORD serial; const storage_dev_t *dev = storage_dev();
        if (!dev || !dev->identity || dev->identity(cid) || f_getlabel(SYS_DRV, lab, &serial) != FR_OK ||
            !cardguard_accept(&system_guard, cid, storage_card_sectors(), serial)) {
            ok = 0; if (system_guard.missing) card_notice(2);
        }
    }
    snprintf(b, sizeof b, "sys: SD card partition 1: %s (FatFs %d, label \"%s\")", ok ? "= system drive" : "not usable", (int)r, lab);
    dbg_log(b);
    if (!ok) {
        f_mount(0, SYS_DRV, 0);
        VolToPart[1].pd = SDPART_PD_USB;
        VolToPart[1].pt = 0;
        return -1;
    }
    sd.on_sd = 1;
    sd.unit = -1;
    mounted_ok("SD card partition 1", storage_card_sectors());
    card_notice(0);
    return 0;
}

int sysdrive_on_sd(void) {
    FS_GUARD; return sd.mounted && sd.on_sd; }

void sysdrive_set_boot_mode(int boot_mode)
{
    sd.pref = sdpart_sys_pref(boot_mode);
    char b[80];
    snprintf(b, sizeof b, "sys: boot-mode %d: system drive = %s", boot_mode, sdpart_pref_name(sd.pref));
    dbg_log(b);
}

// (sdtest.c, the use-sd flag) Leave the USB key and run this boot with "1:"
// = the SD card's p1, the single layout without the firmware's part. 0 = on
// the card; -1 = no usable system card, back on the key; -2 = neither.
int sysdrive_use_sd_once(void (*tick)(void))
{
    if (!sysdrive_flush(5000)) return -1;      // nothing of the key's may be left queued
    unmount();
    sd.pref = SDPART_SYS_SD_FIRST;
    sd_tried_gen = -1;
    void (*hook)(void) = storage_get_busy_hook();
    storage_set_busy_hook(tick);
    uint64_t d = deadline_ms(5000);
    while (!expired(d) && storage_system_card() < 0) { storage_poll(); if (tick) tick(); }
    storage_set_busy_hook(hook);
    if (storage_system_card() == 1 && try_sd() == 0) return 0;
    dbg_log("sys: use-sd: no usable system card, back to the USB key");
    sd.pref = SDPART_SYS_USB_ONLY;
    memset(sd.rejected, 0, sizeof sd.rejected);
    sd.seen_msc_gen = usbmsc_generation() - 1;  // look at the units again
    return sysdrive_wait(8000, tick) ? -1 : -2;
}

// USB units still being probed, or ready and not yet looked at.
static int usb_pending(void)
{
    for (int u = 0; u < USBMSC_MAX; u++) {
        int s = usbmsc_state(u);
        uint32_t hg = 0;
        if (s == MSC_PROBING || (s == MSC_READY && usbmsc_hc_present(u, &hg) && sd.rejected[u] != hg + 1)) return 1;
    }
    return 0;
}

// The SD side of the choice: 1 = mounted from the card now.
static int sd_step(void)
{
    if (sd.pref == SDPART_SYS_USB_ONLY) return 0;
    if (sd.pref == SDPART_SYS_USB_FIRST && usb_pending()) return 0;
    if (storage_system_card() != 1) return 0;
    if (sd_tried_gen == (int)storage_generation()) return 0;   // tried this card state already
    return try_sd() == 0;
}

void sysdrive_kernel_init(void)
{
    dbg_log("sys: system drive support (USB mass storage, SD card partition 1) on");
}

void sysdrive_kernel_frame(void)
{
    // sd-stall: the frame pump runs this inside every present; with L_FS held
    // by another core (an install's card work on core 0: up to ~0.3 s for one
    // unit) this frame's drain/poll waits for the next frame instead.
    FS_TRY_GUARD(fs_ok);
    if (!fs_ok) return;
    // Drain the write queue: up to ~1 ms per frame of starting commands
    // that finish at once; a slow one is only polled.
    if (wq_count) {
        uint64_t d = read_cntpct() + read_cntfrq() / 1000;
        while (wq_count && !wq_pump(0) && !wq_fly && read_cntpct() < d) {
            if (!wq_may_start()) break;                     // reads going on: hold (wq_pump counted it)
        }
    }
    usbmsc_poll();
    if (sd.on_sd) {
        // the card went away (or was re-probed as something else)
        if (storage_system_card() != 1) {
            dbg_log("sys: SD card system partition gone");
            cardguard_removed(&system_guard); unmount(); card_notice(1);
        }
        else return;
    }
    if (!sd.mounted && sd_step()) return;
    /* A single-card session never adopts a different key/card after loss.
     * Reinsert the original, or power off. No old write queue is replayed. */
    if (system_guard.missing) return;
    // SD first: no USB key while the card's probe is still out
    if (!sd.mounted && sd.pref == SDPART_SYS_SD_FIRST && storage_system_card() < 0) return;
    uint32_t g = usbmsc_generation();
    if (g == sd.seen_msc_gen) return;
    sd.seen_msc_gen = g;
    if (!sd.mounted) {   // pinned status line (F3 overlay) until the drive mounts
        static const char *sn[] = { "-", "probing", "ready", "no medium", "failed" };
        char b[100];
        int n = snprintf(b, sizeof b, "usb disks:");
        for (int u = 0; u < USBMSC_MAX && n < (int)sizeof b; u++)
            if (usbmsc_state(u)) n += snprintf(b + n, sizeof b - (size_t)n, " [%d %s %s %lluMB %s]", u, sn[usbmsc_state(u)],
                                               usbmsc_desc(u), (unsigned long long)(usbmsc_sectors(u) >> 11), usbmsc_error(u));
        if (n == 10) snprintf(b + n, sizeof b - (size_t)n, " none");
        dbg_pin(5, b);
        dbg_log(b);
    }
    // our unit went away / not ready any more?
    if (sd.unit >= 0 && usbmsc_state(sd.unit) != MSC_READY) unmount();
    if (sd.mounted) return;
    for (int u = 0; u < USBMSC_MAX; u++) {
        uint32_t hg = 0;
        if (!usbmsc_hc_present(u, &hg)) { sd.rejected[u] = 0; continue; }
        if (usbmsc_state(u) != MSC_READY || sd.rejected[u] == hg + 1) continue;
        if (try_unit(u) == 0) return;
        sd.rejected[u] = hg + 1;
    }
}

int sysdrive_wait(uint32_t max_ms, void (*tick)(void))
{
    uint64_t d = deadline_ms(max_ms);
    // The SD card is probed here too when it may hold the system (single
    // layout); its busy frames draw the caller's tick, not the dashboard.
    void (*hook)(void) = storage_get_busy_hook();
    int sd_may = sd.pref != SDPART_SYS_USB_ONLY;
    if (sd_may) storage_set_busy_hook(tick);
    int r = 0;
    while (!expired(d)) {
        if (sd_may) storage_poll();
        sysdrive_kernel_frame();
        if (sd.mounted) { r = 1; break; }
        int pending = usb_pending();
        if (sd_may && storage_system_card() < 0) pending = 1;              // the card's first probe
        if (sd_may && storage_system_card() == 1 && sd_tried_gen != (int)storage_generation()) pending = 1;
        if (!pending) break;
        if (tick) tick();
    }
    if (sd_may) storage_set_busy_hook(hook);
    return r || sd.mounted;
}
