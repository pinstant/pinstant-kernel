// artcache.c - see artcache.h. GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "artcache.h"
#include "still.h"
#include "liveview.h"
#include "storage.h"
#include "storage_int.h"
#include "subsystem_guard.h"
#include "../fatfs/ff.h"
#include "../lib/zstd.h"

uint64_t st_ms(void);
int64_t  st_wall_time(void);
void     st_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#define RAW_BYTES ((size_t)STILL_W * STILL_H_PX * 4)
#define GAP_MS    40                     // between steps: the dashboard's own card calls go first

// One job at a time; a second quit while one is queued is not captured (it
// is captured at its next quit). The foreground fills a job only when the
// slot is free and publishes it with `state`; whoever claims `owner` steps it.
enum { J_FREE, J_RAW, J_PACKED };
static struct {
    char      key[72];
    uint32_t *raw;                       // J_RAW: 960x540 XRGB
    uint8_t  *z;                         // J_PACKED: header + data
    size_t    zn;
    int64_t   created;
} job;
static uint32_t j_state;                 // J_* (atomic)
static uint32_t j_owner;                 // a step or a cancel is inside (atomic)
static uint32_t j_bg;                    // core 0's chore loop steps it (atomic)
static uint64_t j_next_ms;

static int  claim(void) { uint32_t z = 0; return __atomic_compare_exchange_n(&j_owner, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
static void release(void) { __atomic_store_n(&j_owner, 0, __ATOMIC_RELEASE); }
static uint32_t state(void) { return __atomic_load_n(&j_state, __ATOMIC_ACQUIRE); }
static void set_state(uint32_t s) { __atomic_store_n(&j_state, s, __ATOMIC_RELEASE); }
int artcache_pending(void) { return state() != J_FREE; }

void artcache_path(char *o, unsigned long n, const char *key) { snprintf(o, n, ARTCACHE_DIR "/%s/" ARTCACHE_FILE, key); }

static int key_ok(const char *key)
{
    return key && key[0] && strlen(key) < sizeof job.key && !strchr(key, '/') && !strchr(key, '\\') &&
           strcmp(key, ".") && strcmp(key, "..");
}

int artcache_plain(const uint32_t *px, unsigned w, unsigned h)
{
    if (!px || w < 8 || h < 8) return 1;
    enum { GX = 64, GY = 36 };
    unsigned bins[32] = { 0 }, n = 0;
    uint64_t sum = 0;
    for (unsigned gy = 0; gy < GY; gy++)
        for (unsigned gx = 0; gx < GX; gx++) {
            uint32_t p = px[(size_t)((gy * 2 + 1) * h / (GY * 2)) * w + (gx * 2 + 1) * w / (GX * 2)];
            unsigned r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            unsigned y = (r * 77 + g * 150 + b * 29) >> 8;
            bins[y >> 3]++; sum += y; n++;
        }
    if (sum < (uint64_t)n * 10) return 1;                 // black, or nearly: a fade or nothing drawn yet
    unsigned top = 0;
    for (int i = 0; i < 32; i++) {
        unsigned c = bins[i] + (i ? bins[i - 1] : 0);     // two neighbouring bins: a gentle gradient is still flat
        if (c > top) top = c;
    }
    return top * 100 > n * 94;                            // 94% one tone: a flat loading screen
}

static int exists(const char *key)
{
    char p[200];
    artcache_path(p, sizeof p, key);
    FS_GUARD;
    FILINFO fi;
    return f_stat(p, &fi) == FR_OK;
}

static int want(const char *key)
{
    if (!key_ok(key) || !storage_mounted() || games_has_own_art(key)) return 0;
    if (state() != J_FREE) return 0;                      // busy (or this very game queued)
    return !exists(key);
}

void artcache_game_quit(const char *key, int owns_display)
{
    if (!owns_display || !want(key)) return;
    uint32_t *raw = malloc(RAW_BYTES);
    if (!raw) return;
    if (!liveview_grab_small(raw) || artcache_plain(raw, STILL_W, STILL_H_PX)) {
        st_log("artcache: %s: no picture worth keeping at its quit", key);
        free(raw);
        return;
    }
    snprintf(job.key, sizeof job.key, "%s", key);
    job.raw = raw; job.z = 0; job.zn = 0;
    job.created = st_wall_time();
    set_state(J_RAW);
    st_log("artcache: %s: picture taken at its quit (written in the background)", key);
}

void artcache_game_suspended(const char *key)
{
    if (!want(key)) return;
    uint32_t *raw = malloc(RAW_BYTES);
    if (!raw) return;
    // the still just made (in memory: a copy, no card read); the snapshot
    // and its still may go later (quit, budget), this picture stays
    if (liveview_still_read(key, raw, RAW_BYTES, 0) != 0 || artcache_plain(raw, STILL_W, STILL_H_PX)) { free(raw); return; }
    snprintf(job.key, sizeof job.key, "%s", key);
    job.raw = raw; job.z = 0; job.zn = 0;
    job.created = st_wall_time();
    set_state(J_RAW);
    st_log("artcache: %s: its suspend still kept as its card art (written in the background)", key);
}

static void drop(void)
{
    free(job.raw); free(job.z);
    job.raw = 0; job.z = 0; job.zn = 0;
    set_state(J_FREE);
}

static void unlink_key(const char *key)
{
    char p[200], t[220];
    artcache_path(p, sizeof p, key);
    snprintf(t, sizeof t, "%s.pin-tmp", p);
    FS_GUARD;
    f_unlink(t);
    f_unlink(p);
    snprintf(p, sizeof p, ARTCACHE_DIR "/%s", key);
    f_unlink(p);                                          // the folder, once empty
}

void artcache_remove(const char *key)
{
    if (!key_ok(key)) return;
    // a job for it: cancelled (the step in flight, if any, finishes first)
    while (!claim()) { }
    if (state() != J_FREE && !strcmp(job.key, key)) drop();
    release();
    if (storage_mounted()) unlink_key(key);
}

// ---- the background steps ----
static int pack(void)
{
    size_t cap = sizeof(struct still_hdr) + ZSTD_compressBound(RAW_BYTES);
    uint8_t *z = malloc(cap);
    if (!z) return -1;
    struct still_hdr h;
    size_t zn = ZSTD_compress(z + sizeof h, cap - sizeof h, job.raw, RAW_BYTES, 3);
    uint32_t sum = still_sum(job.raw, RAW_BYTES);
    if (ZSTD_isError(zn) || zn >= RAW_BYTES) {            // noise: kept plain
        free(z);
        z = malloc(sizeof h + RAW_BYTES);
        if (!z) return -1;
        memcpy(z + sizeof h, job.raw, RAW_BYTES);
        still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_RAW, (uint32_t)RAW_BYTES, sum, 1920, 1080, job.created);
        zn = RAW_BYTES;
    } else still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_ZSTD, (uint32_t)zn, sum, 1920, 1080, job.created);
    memcpy(z, &h, sizeof h);
    free(job.raw); job.raw = 0;
    job.z = z; job.zn = sizeof h + zn;
    return 0;
}

static int write_out(void)
{
    char d[160], p[200], t[220];
    snprintf(d, sizeof d, ARTCACHE_DIR "/%s", job.key);
    artcache_path(p, sizeof p, job.key);
    snprintf(t, sizeof t, "%s.pin-tmp", p);
    FS_GUARD;
    if (!storage_mounted()) return -1;
    f_mkdir("/pinstant");
    f_mkdir(ARTCACHE_DIR);
    f_mkdir(d);
    FIL f;
    UINT bw;
    if (f_open(&f, t, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    int ok = f_write(&f, job.z, (UINT)job.zn, &bw) == FR_OK && bw == job.zn;
    ok = f_sync(&f) == FR_OK && ok;
    f_close(&f);
    FILINFO fi;
    if (ok && f_stat(p, &fi) == FR_OK) { f_unlink(t); return 0; }   // one appeared meanwhile: the first stays
    if (ok) ok = f_rename(t, p) == FR_OK;
    if (!ok) f_unlink(t);
    return ok ? 0 : -1;
}

int artcache_step(void)
{
    if (state() == J_FREE || !claim()) return 0;
    int r = 0;
    switch (state()) {
    case J_RAW:
        if (pack()) { st_log("artcache: %s: no memory to pack its picture", job.key); drop(); }
        else set_state(J_PACKED);
        r = 1;
        break;
    case J_PACKED:
        if (write_out()) st_log("artcache: %s: its picture was not written", job.key);
        else st_log("artcache: %s: picture kept as its card art (%lu bytes)", job.key, (unsigned long)job.zn);
        drop();
        r = 1;
        break;
    }
    release();
    return r;
}

static void tick(void)
{
    if (state() == J_FREE) return;
    uint64_t now = st_ms();
    if (now < j_next_ms) return;
    j_next_ms = now + GAP_MS;
    artcache_step();
}

void artcache_chore(void)
{
    if (!__atomic_load_n(&j_bg, __ATOMIC_ACQUIRE)) __atomic_store_n(&j_bg, 1, __ATOMIC_RELEASE);
    tick();
}

void artcache_frame(void)
{
    if (__atomic_load_n(&j_bg, __ATOMIC_ACQUIRE)) return;   // core 0 has it
    tick();
}
