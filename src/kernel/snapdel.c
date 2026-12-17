// snapdel.c - see snapdel.h. GPL-2.0-or-later.
//
// One step does one small thing under L_FS (held for the whole step, so a
// card change can't land in the middle): remove an empty tombstone folder,
// remove a small file, or cut the last chunk off a big one. f_unlink of a
// whole snapshot frees every cluster in one call; on FAT32 that is a read
// and two writes per 128 clusters, all with the card lock held. Truncating
// from the end in chunks keeps each step short. On FAT32 each truncate
// first follows the chain from the start (FatFs has no backward seek), so
// the chunk grows with the file (an eighth of it, at least 8 MB): about a
// dozen steps for a big snapshot, whatever its size. On exFAT a snapshot is
// usually one contiguous run and every step is cheap.
//
// No state is kept between steps but the "work may be waiting" flag: each
// step finds the first tombstone again, so a card swap, a power cut or two
// tombstones need nothing special.
//
// Who steps: core 0's chore loop once it has run (sd_bg), else the frame
// path. sd_owner keeps the two from stepping at the same time.
#include <stdio.h>
#include <string.h>
#include "snapdel.h"
#include "suspend.h"
#include "storage.h"
#include "storage_int.h"
#include "subsystem_guard.h"
#include "../fatfs/ff.h"

#define CHUNK_MIN   (8ull << 20)          // the least a truncate step cuts off
#define GAP_MS      40                    // between steps: the dashboard's own card calls go first
#define GEN_POLL_MS 500                   // how often an idle job looks for a new card (boot sweep)

static uint32_t sd_pending;               // a tombstone may exist (atomic)
static uint32_t sd_owner;                 // somebody is inside a step (atomic)
static uint32_t sd_bg;                    // core 0's chore loop steps the job (atomic)
static uint32_t sd_gen;                   // storage generation the sweep last saw (owner only)
static uint64_t sd_next_ms, sd_gen_ms;    // owner only
static uint32_t sd_seq;                   // tombstone name counter (foreground only)
static uint32_t sd_steps, sd_removed;     // owner only: for the log line

static int  sd_try_claim(void) { uint32_t z = 0; return __atomic_compare_exchange_n(&sd_owner, &z, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
static void sd_release(void) { __atomic_store_n(&sd_owner, 0, __ATOMIC_RELEASE); }
static void sd_set_pending(void) { __atomic_store_n(&sd_pending, 1, __ATOMIC_RELEASE); }
int snapdel_pending(void) { return __atomic_load_n(&sd_pending, __ATOMIC_ACQUIRE) != 0; }

int snapdel_is_tombstone(const char *name)
{
    return name && !strncmp(name, SNAPDEL_PREFIX, sizeof SNAPDEL_PREFIX - 1);
}

int snapdel_retire(const char *key)
{
    if (!key || !key[0] || snapdel_is_tombstone(key) || strchr(key, '/')) return -1;
    char from[160], to[200];
    snprintf(from, sizeof from, SUSPEND_DIR "/%s", key);
    FS_GUARD;
    FILINFO fi;
    if (f_stat(from, &fi) != FR_OK) return 1;               // no snapshot folder
    if (!(fi.fattrib & AM_DIR)) return -1;
    for (int tries = 0; tries < 100; tries++) {
        // a name no earlier tombstone has (one may still be going, or be
        // left from before a reboot: the counter starts again at boot)
        snprintf(to, sizeof to, SUSPEND_DIR "/" SNAPDEL_PREFIX "%s-%u", key, (unsigned)sd_seq++);
        FRESULT r = f_rename(from, to);
        if (r == FR_OK) {
            sd_set_pending();
            st_log("suspend: %s's snapshot goes in the background", key);
            return 0;
        }
        if (r != FR_EXIST) break;
    }
    return -1;
}

uint64_t snapdel_bytes(const char *name)
{
    if (!snapdel_is_tombstone(name)) return 0;
    char path[300];
    int l = snprintf(path, sizeof path, SUSPEND_DIR "/%s", name);
    if (l <= 0 || l >= (int)sizeof path - 2) return 0;
    FS_GUARD;
    DIR d;
    FILINFO fi;
    uint64_t sum = 0;
    if (f_opendir(&d, path) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) if (!(fi.fattrib & AM_DIR)) sum += fi.fsize;
    f_closedir(&d);
    return sum;
}

// The first entry of folder `path` (any kind) into *fi. 1 = found.
static int first_entry(const char *path, FILINFO *fi, int tombstones_only)
{
    DIR d;
    int found = 0;
    if (f_opendir(&d, path) != FR_OK) return 0;
    while (f_readdir(&d, fi) == FR_OK && fi->fname[0]) {
        if (tombstones_only && (!(fi->fattrib & AM_DIR) || !snapdel_is_tombstone(fi->fname))) continue;
        found = 1;
        break;
    }
    f_closedir(&d);
    return found;
}

// One step with L_FS held. 1 = did something (more may follow), 0 = nothing left.
static int step_locked(void)
{
    if (!storage_mounted()) return 0;
    FILINFO fi;
    char path[300];
    if (!first_entry(SUSPEND_DIR, &fi, 1)) return 0;
    snprintf(path, sizeof path, SUSPEND_DIR "/%s", fi.fname);
    // walk down to the first leaf (a snapshot folder holds files only, but a
    // stray subfolder must not stop the sweep); empty folders go as found
    for (int depth = 0; depth < 6; depth++) {
        size_t l = strlen(path);
        FILINFO e;
        if (!first_entry(path, &e, 0)) {                      // an empty folder
            int top = depth == 0;
            if (f_unlink(path) != FR_OK) return -1;
            if (top) {
                st_log("suspend: removed %s in the background (%u steps)", path + sizeof SUSPEND_DIR, (unsigned)sd_steps);
                sd_removed++;
                sd_steps = 0;
            }
            return 1;
        }
        if (l + strlen(e.fname) + 2 >= sizeof path) return -1;
        snprintf(path + l, sizeof path - l, "/%s", e.fname);
        if (e.fattrib & AM_DIR) continue;
        uint64_t size = e.fsize, chunk = size / 8 > CHUNK_MIN ? size / 8 : CHUNK_MIN;
        if (size <= chunk) return f_unlink(path) == FR_OK ? 1 : -1;
        FIL f;
        if (f_open(&f, path, FA_WRITE) != FR_OK) return -1;
        FRESULT r = f_lseek(&f, size - chunk);
        if (r == FR_OK) r = f_truncate(&f);
        FRESULT rc = f_close(&f);
        return r == FR_OK && rc == FR_OK ? 1 : -1;
    }
    return -1;
}

int snapdel_step(void)
{
    if (!sd_try_claim()) return 1;                            // the other side is inside a step
    int r;
    {
        FS_GUARD;
        // the card changed (boot, swap, format): look for tombstones on it
        uint32_t g = storage_mounted() ? storage_generation() : 0;
        if (g && g != sd_gen) { sd_gen = g; sd_set_pending(); }
        // cleared before the step: a retire meanwhile sets it again
        __atomic_store_n(&sd_pending, 0, __ATOMIC_RELEASE);
        r = step_locked();
        if (r > 0) { sd_set_pending(); sd_steps++; }
    }
    if (r < 0) st_log("suspend: a background snapshot removal step failed (tried again after the next card change)");
    sd_release();
    return r > 0;
}

static void tick(void)
{
    uint64_t now = st_ms();
    if (!snapdel_pending()) {
        if (now < sd_gen_ms) return;
        sd_gen_ms = now + GEN_POLL_MS;
        uint32_t g = storage_mounted() ? storage_generation() : 0;
        if (!g || g == sd_gen) return;                        // nothing new: idle
    }
    if (now < sd_next_ms) return;
    sd_next_ms = now + GAP_MS;
    snapdel_step();
}

void snapdel_chore(void)
{
    if (!__atomic_load_n(&sd_bg, __ATOMIC_ACQUIRE)) __atomic_store_n(&sd_bg, 1, __ATOMIC_RELEASE);
    tick();
}

void snapdel_frame(void)
{
    if (__atomic_load_n(&sd_bg, __ATOMIC_ACQUIRE)) return;   // core 0 has it
    tick();
}
