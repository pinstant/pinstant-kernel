#include "appthreads.h"
// suspend.c - suspend to disk (docs/suspend-design.md, phase S2).
//
// A frozen game (loader.c, PROG_SUSPENDED at an ABI pause point) is written
// to /pinstant/suspend/<key>/suspend.pss on the game card:
//
//   struct snap_hdr (512 bytes, plain)
//   one zstd frame (level 1, content checksum) of records:
//     struct prog                     the kernel's program record, verbatim
//     u32 n, n x { u32 block, 2 MB }  game-slot blocks the program touched
//                                     (access flag, mmu.c)
//     abi_snapshot_save()             files, GPU buffers (+ contents), audio,
//                                     overlay tab
//     u32 SNAP_END
//
// The program's memory comes back at the same addresses, so every pointer
// in it stays valid. Its stack still holds kernel frames (it was frozen
// inside an ABI call), and its boot block and ABI table pointers point into
// the kernel, so an image is only valid for the kernel build that wrote it
// (kernel_hash = sha256 of the kernel's text + rodata). Phase S3 (the pin
// page) lifts that. GPU buffers are re-created at their old addresses
// (v3d_bo_create_at).
//
// GPL-2.0-or-later (this project). Agent A.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "suspend.h"
#include "artcache.h"                      // a game without art keeps its still as card art
#include "snapdel.h"                       // a quit game's snapshot goes in the background
#include "applife.h"                         // app_suspend_list entries
#include "liveview.h"                        // agent D: the last-frame still beside the snapshot
#include "loader.h"
#include "loader_int.h"
#include "storage_int.h"
#include "storage.h"
#include "mmu.h"
#include "kernel.h"
#include "dbg.h"
#include "hvs.h"
#include "fb.h"
#include "sysui_draw.h"
#include "liverun.h"
#include "../lib/sha256.h"
#include "../lib/zstd.h"

#define SNAP_MAGIC   "PINSUSP1"
#define SNAP_VERSION 1
#define SNAP_KIND_IMAGE 1
#define SNAP_END     0x444E4553u          // "SEND"
#define BLOCK        (2u << 20)
#define GAME_BASE    0x80000000ULL
#define NBLOCKS      512
#define IOBUF        (1u << 20)
#define ZLEVEL       1

struct snap_hdr {
    char     magic[8];                    // "PINSUSP1"
    uint32_t version, kind;               // SNAP_VERSION, SNAP_KIND_IMAGE
    int64_t  created_unix;                // wall time of the suspend (0 = unknown)
    uint64_t frozen_prog_us;              // the program's time_us() at the freeze
    uint64_t raw_bytes, comp_bytes;       // payload before / after zstd
    uint8_t  kernel_hash[32];             // sha256 of the kernel's text + rodata
    uint8_t  elf_sha256[32];              // the ELF that ran (engine's for engine-run games)
    uint8_t  saves_digest[32];            // names, sizes, times of the save folder
    char     key[72];                     // game id (the game, also for engine-run games)
    char     prog_id[72];                 // what ran (the engine for engine-run games)
    char     title[64];                   // for listings
    uint32_t prog_size;                   // sizeof(struct prog)
    uint32_t n_blocks;                    // memory blocks in the payload
    uint32_t abi_major;
    uint32_t game_version;
    uint8_t  _pad[512 - 8 - 8 - 8 - 8 - 16 - 96 - 72 - 72 - 64 - 16];
};
_Static_assert(sizeof(struct snap_hdr) == 512, "snapshot header is 512 bytes");

// ------------------------------------------------------------- helpers ---
static void wd_feed(void)
{
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
}

const char *suspend_key(const struct prog *p)
{
    return p->egame_id[0] ? p->egame_id : p->id;
}

static void snap_dir(char *o, size_t n, const char *key) { snprintf(o, n, SUSPEND_DIR "/%s", key); }
static void snap_path(char *o, size_t n, const char *key) { snprintf(o, n, SUSPEND_DIR "/%s/suspend.pss", key); }

extern char _data[];
static uint8_t khash[32];
static int khash_ok;
static const uint8_t *kernel_hash(void)
{
    if (!khash_ok) {
        sha256((const void *)0x80000, (size_t)((uintptr_t)_data - 0x80000), khash);
        khash_ok = 1;
    }
    return khash;
}

static int file_sha256(const char *path, uint8_t out[32])
{
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    uint8_t *b = malloc(IOBUF);
    if (!b) { f_close(&f); return -1; }
    sha256_ctx c;
    sha256_init(&c);
    UINT br;
    int r = 0;
    for (;;) {
        if (f_read(&f, b, IOBUF, &br) != FR_OK) { r = -1; break; }
        if (!br) break;
        sha256_update(&c, b, br);
        wd_feed();
    }
    sha256_final(&c, out);
    free(b);
    f_close(&f);
    return r;
}

// Names, sizes and times of everything in the save folder (recursive), so a
// later resume can tell that the saves changed meanwhile (cloud sync, another
// console). Recorded now; the dashboard prompt comes with the rc7 calls.
static void dir_digest(sha256_ctx *c, char *path, size_t cap, int depth)
{
    DIR d;
    FILINFO fi;
    if (depth > 8 || f_opendir(&d, path) != FR_OK) return;
    size_t l = strlen(path);
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (strstr(fi.fname, ".pin-tmp")) continue;
        sha256_update(c, fi.fname, strlen(fi.fname) + 1);
        sha256_update(c, &fi.fsize, sizeof fi.fsize);
        sha256_update(c, &fi.fdate, sizeof fi.fdate);
        sha256_update(c, &fi.ftime, sizeof fi.ftime);
        if ((fi.fattrib & AM_DIR) && l + strlen(fi.fname) + 2 < cap) {
            snprintf(path + l, cap - l, "/%s", fi.fname);
            dir_digest(c, path, cap, depth + 1);
            path[l] = 0;
        }
    }
    f_closedir(&d);
}
static void saves_digest(const struct prog *p, uint8_t out[32])
{
    char path[300];
    snprintf(path, sizeof path, "%s", p->save_dir);
    sha256_ctx c;
    sha256_init(&c);
    dir_digest(&c, path, sizeof path, 0);
    sha256_final(&c, out);
}

// ------------------------------------------------------ progress panel ---
// A small card in the middle of the screen on the mini-dash's HVS slot
// (free while we run: the panel closed before the freeze).
#define PANEL_SLOT 3
#define PW 560
#define PH 168
static uint32_t panel_px[PW * PH] __attribute__((aligned(64)));
static uint64_t panel_last_ms;
static int panel_on;

static void panel_draw(const char *title, const char *line, int permille)
{
    struct surf s = { panel_px, PW, PH, PW };
    sysui_fonts_init();
    su_fill(&s, 0, 0, PW, PH, SU_VOID);
    su_rrect(&s, 0, 0, PW, PH, 24, SU_CARBON);
    su_text(&s, &sysui_f_title, 32, 26, title, SU_WHITE, PW - 32);
    su_text(&s, &sysui_f_small, 32, 66, line, SU_MIST, PW - 32);
    int bw = PW - 64, fw = permille < 0 ? 0 : bw * (permille > 1000 ? 1000 : permille) / 1000;
    su_rrect(&s, 32, 112, bw, 12, 6, SU_SLATE);
    if (fw > 0) su_rrect_grad(&s, 32, 112, fw < 12 ? 12 : fw, 12, 6, SU_RASP_DEEP, SU_RASP_LIGHT);
    dcache_clean_range(panel_px, sizeof panel_px);
    hvs_set_overlay(PANEL_SLOT, panel_px, PW, PH, PW * 4, (int)(width - PW) / 2, (int)(height - PH) / 2);
    hvs_refresh();
    panel_on = 1;
}
static void panel_off(void)
{
    if (!panel_on) return;
    hvs_set_overlay(PANEL_SLOT, 0, 0, 0, 0, 0, 0);
    hvs_refresh();
    panel_on = 0;
}

// ------------------------------------------------------- stream state ---
static struct {
    FIL f;
    int writing, failed;
    int frame_done;                       // reading: the zstd frame ended (checksum checked)
    ZSTD_CCtx *cc;
    ZSTD_DCtx *dc;
    uint8_t *buf;                         // compressed bytes (out when writing, in when reading)
    size_t bpos, blen;
    uint64_t raw, comp, total;            // raw bytes so far, compressed bytes, expected raw
    const char *title;
    const char *verb;
} io;

static void progress(void)
{
    uint64_t now = st_ms();
    wd_feed();
    if (now - panel_last_ms < 200) return;
    panel_last_ms = now;
    char line[96];
    snprintf(line, sizeof line, "%s  %llu MB", io.verb, (unsigned long long)(io.raw >> 20));
    panel_draw(io.title, line, io.total ? (int)(io.raw * 1000 / io.total) : -1);
}

static int out_flush(void)
{
    UINT bw;
    if (io.bpos && (f_write(&io.f, io.buf, (UINT)io.bpos, &bw) != FR_OK || bw != io.bpos)) return -1;
    io.comp += io.bpos;
    io.bpos = 0;
    return 0;
}

static int compress_some(const void *data, uint64_t n, ZSTD_EndDirective end)
{
    ZSTD_inBuffer in = { data, (size_t)n, 0 };
    for (;;) {
        ZSTD_outBuffer out = { io.buf + io.bpos, IOBUF - io.bpos, 0 };
        size_t r = ZSTD_compressStream2(io.cc, &out, &in, end);
        if (ZSTD_isError(r)) { st_log("suspend: zstd: %s", ZSTD_getErrorName(r)); return -1; }
        io.bpos += out.pos;
        if (io.bpos > IOBUF - 64 * 1024 && out_flush()) return -1;
        if (end == ZSTD_e_end ? r == 0 : in.pos == in.size) return 0;
        if (io.bpos == IOBUF && out_flush()) return -1;
    }
}

int snap_put(const void *data, uint64_t n)
{
    if (!io.writing || io.failed) return -1;
    const uint8_t *p = data;
    while (n) {                                      // 4 MB at a time: progress + watchdog
        uint64_t k = n > (4u << 20) ? (4u << 20) : n;
        if (compress_some(p, k, ZSTD_e_continue)) { io.failed = 1; return -1; }
        p += k; n -= k; io.raw += k;
        progress();
    }
    return 0;
}

int snap_get(void *data, uint64_t n)
{
    if (io.writing || io.failed) return -1;
    uint8_t *p = data;
    while (n) {
        uint64_t k = n > (4u << 20) ? (4u << 20) : n;
        ZSTD_outBuffer out = { p, (size_t)k, 0 };
        while (out.pos < out.size) {
            if (io.bpos == io.blen) {
                UINT br;
                if (f_read(&io.f, io.buf, IOBUF, &br) != FR_OK || !br) { io.failed = 1; return -1; }
                io.bpos = 0; io.blen = br; io.comp += br;
            }
            ZSTD_inBuffer in = { io.buf, io.blen, io.bpos };
            size_t r = ZSTD_decompressStream(io.dc, &out, &in);
            io.bpos = in.pos;
            if (ZSTD_isError(r)) { st_log("suspend: zstd: %s", ZSTD_getErrorName(r)); io.failed = 1; return -1; }
            if (r == 0) {
                io.frame_done = 1;
                if (out.pos < out.size) { io.failed = 1; return -1; }   // frame ended early
            }
        }
        p += k; n -= k; io.raw += k;
        progress();
    }
    return 0;
}

// After the last record: the frame must end here, which also checks its
// content checksum (zstd verifies it when it reaches the frame end).
static int snap_get_end(void)
{
    uint8_t extra;
    if (io.frame_done) return 0;
    for (;;) {
        if (io.bpos == io.blen) {
            UINT br;
            if (f_read(&io.f, io.buf, IOBUF, &br) != FR_OK || !br) return -1;
            io.bpos = 0; io.blen = br;
        }
        ZSTD_outBuffer out = { &extra, 1, 0 };
        ZSTD_inBuffer in = { io.buf, io.blen, io.bpos };
        size_t r = ZSTD_decompressStream(io.dc, &out, &in);
        io.bpos = in.pos;
        if (ZSTD_isError(r) || out.pos) return -1;
        if (r == 0) return 0;
    }
}

static void io_end(void)
{
    if (io.cc) ZSTD_freeCCtx(io.cc);
    if (io.dc) ZSTD_freeDCtx(io.dc);
    free(io.buf);
    memset(&io, 0, sizeof io);
}

// ---------------------------------------------------------- listing ---
static struct { int valid; uint32_t gen; char key[72]; } latest;
static void latest_dirty(void) { latest.valid = 0; }

static int read_hdr_at(const char *path, struct snap_hdr *h, uint64_t *fsize)
{
    FIL f;
    UINT br;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    int r = f_read(&f, h, sizeof *h, &br) == FR_OK && br == sizeof *h ? 0 : -1;
    if (fsize) *fsize = f_size(&f);
    f_close(&f);
    if (r || memcmp(h->magic, SNAP_MAGIC, 8) || h->version != SNAP_VERSION) return -1;
    h->key[sizeof h->key - 1] = 0; h->prog_id[sizeof h->prog_id - 1] = 0; h->title[sizeof h->title - 1] = 0;
    return 0;
}

static int read_hdr(const char *key, struct snap_hdr *h, uint64_t *fsize)
{
    char path[160];
    snap_path(path, sizeof path, key);
    return read_hdr_at(path, h, fsize);
}

static int hdr_restorable(const struct snap_hdr *h)
{
    return h->kind == SNAP_KIND_IMAGE && h->prog_size == sizeof(struct prog) &&
           !memcmp(h->kernel_hash, kernel_hash(), 32);
}

int suspend_exists(const char *key)
{
    struct snap_hdr h;
    if (!storage_mounted() || !key || !key[0]) return 0;
    return read_hdr(key, &h, 0) == 0 && hdr_restorable(&h);
}

const char *suspend_latest(void)
{
    if (!storage_mounted()) return 0;
    uint32_t g = storage_generation();
    if (latest.valid && latest.gen == g) return latest.key[0] ? latest.key : 0;
    latest.valid = 1; latest.gen = g; latest.key[0] = 0;
    DIR d;
    FILINFO fi;
    int64_t best = -1;
    if (f_opendir(&d, SUSPEND_DIR) != FR_OK) return 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR) || snapdel_is_tombstone(fi.fname)) continue;
        struct snap_hdr h;
        if (read_hdr(fi.fname, &h, 0) || !hdr_restorable(&h)) continue;
        if (h.created_unix > best) { best = h.created_unix; snprintf(latest.key, sizeof latest.key, "%s", fi.fname); }
    }
    f_closedir(&d);
    return latest.key[0] ? latest.key : 0;
}

int suspend_scan(struct applife_susp *out, int max)
{
    if (!storage_mounted() || !out || max <= 0) return 0;
    DIR d;
    FILINFO fi;
    int n = 0;
    if (f_opendir(&d, SUSPEND_DIR) != FR_OK) return 0;
    while (n < max && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR) || snapdel_is_tombstone(fi.fname)) continue;   // being removed
        struct snap_hdr h;
        uint64_t size = 0;
        struct applife_susp *e = &out[n];
        memset(e, 0, sizeof *e);
        snprintf(e->id, sizeof e->id, "%s", fi.fname);
        if (read_hdr(fi.fname, &h, &size)) {
            char path[160];
            snap_path(path, sizeof path, fi.fname);
            FILINFO f2;
            if (f_stat(path, &f2) != FR_OK) continue;        // an empty folder: nothing to list
            e->reason = PIN_SUSPEND_BAD_DAMAGED;
            e->bytes = f2.fsize;
        } else {
            e->bytes = size;
            e->created_us = h.created_unix * 1000000LL;
            if (!hdr_restorable(&h)) e->reason = PIN_SUSPEND_BAD_KERNEL;
            else if (games_find(fi.fname) < 0) e->reason = PIN_SUSPEND_BAD_GAME;   // uninstalled since
            else e->valid = 1;
            if (e->valid) {                          // played elsewhere / cloud-synced since? (the shell asks)
                char sp[300];
                uint8_t d[32];
                snprintf(sp, sizeof sp, PIN_SAVES "/%s", fi.fname);
                sha256_ctx c;
                sha256_init(&c);
                dir_digest(&c, sp, sizeof sp, 0);
                sha256_final(&c, d);
                e->saves_changed = memcmp(d, h.saves_digest, 32) != 0;
            }
        }
        n++;
    }
    f_closedir(&d);
    return n;
}

void suspend_delete(const char *key)
{
    if (!key || !key[0] || !storage_mounted()) return;
    // The folder becomes a tombstone (one rename) and its files are removed
    // in the background (snapdel.c), so a quit doesn't wait for the card.
    int r = snapdel_retire(key);
    if (r >= 0) {
        liveview_still_delete(key);                  // agent D: forgets its RAM still (the file went with the folder)
        latest_dirty();
        return;
    }
    char path[160];
    snap_path(path, sizeof path, key);
    if (f_unlink(path) == FR_OK) st_log("suspend: removed the snapshot of %s", key);
    snprintf(path + strlen(path), sizeof path - strlen(path), ".pin-tmp");
    f_unlink(path);
    snap_dir(path, sizeof path, key);
    size_t dl = strlen(path);
    snprintf(path + dl, sizeof path - dl, "/" SUSPEND_CLOUD_FILE);   // a download not imported yet
    f_unlink(path);
    path[dl] = 0;
    liveview_still_delete(key);                      // agent D: its last-frame still goes with it
    f_unlink(path);                                  // only if empty
    latest_dirty();
}

// Space budget (user decision): all snapshots together use at most 10% of
// the card's free space (counting their own space as free); the oldest go
// first. Returns 0 if `keep` survived.
static int apply_budget(const char *keep)
{
    struct { char key[72]; int64_t created; uint64_t size; } e[64];
    int n = 0;
    uint64_t total = 0;
    DIR d;
    FILINFO fi;
    if (f_opendir(&d, SUSPEND_DIR) != FR_OK) return 0;
    uint64_t dying = 0;                              // tombstones: space being freed (snapdel.c)
    while (n < 64 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (!(fi.fattrib & AM_DIR)) continue;
        if (snapdel_is_tombstone(fi.fname)) { dying += snapdel_bytes(fi.fname); continue; }
        struct snap_hdr h;
        uint64_t sz;
        if (read_hdr(fi.fname, &h, &sz)) continue;
        snprintf(e[n].key, sizeof e[n].key, "%s", fi.fname);
        e[n].created = h.created_unix;
        e[n].size = sz;
        total += sz;
        n++;
    }
    f_closedir(&d);
    DWORD fre;
    FATFS *fs;
    if (f_getfree("0:", &fre, &fs) != FR_OK) return 0;
    uint64_t free_b = (uint64_t)fre * fs->csize * 512 + dying;
    uint64_t budget = (free_b + total) / 10;
    int kept = 1;
    while (total > budget && n > 0) {
        int o = -1;                                  // oldest, the new one last
        for (int i = 0; i < n; i++) {
            if (!strcmp(e[i].key, keep) && n > 1) continue;
            if (o < 0 || e[i].created < e[o].created) o = i;
        }
        st_log("suspend: over the space budget (%llu of %llu MB): removing %s",
               (unsigned long long)(total >> 20), (unsigned long long)(budget >> 20), e[o].key);
        if (!strcmp(e[o].key, keep)) kept = 0;
        suspend_delete(e[o].key);
        total -= e[o].size;
        e[o] = e[--n];
    }
    return kept ? 0 : -1;
}

int suspend_room(const struct prog *p)
{
    if (!appthreads_suspendable(p)) return -1;      // its workers are joined on SUSPENDING (pin_threads_quiesce), or it can't go
    if (!storage_mounted() || p->card_gone) return -1;
    uint64_t raw = 0, others = 0;
    for (int i = 0; i < NBLOCKS; i++) if (mmu_track_touched(i)) raw += BLOCK;
    for (int i = 0; p->bos && i < PROG_MAX_BOS; i++) if (p->bos[i].handle) raw += p->bos[i].bo.size;
    uint64_t need = raw / 4 < (1u << 20) ? (1u << 20) : raw / 4;
    DIR d;
    FILINFO fi;
    if (f_opendir(&d, SUSPEND_DIR) == FR_OK) {
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
            struct snap_hdr h;
            uint64_t sz;
            if (!(fi.fattrib & AM_DIR)) continue;
            if (snapdel_is_tombstone(fi.fname)) others += snapdel_bytes(fi.fname);   // being freed: counts as free
            else if (read_hdr(fi.fname, &h, &sz) == 0) others += sz;   // incl. its own old one
        }
        f_closedir(&d);
    }
    DWORD fre;
    FATFS *fs;
    if (f_getfree("0:", &fre, &fs) != FR_OK) return -1;
    uint64_t free_b = (uint64_t)fre * fs->csize * 512;
    return need <= (free_b + others) / 10 ? 0 : -1;    // the budget evicts older snapshots as needed
}

// ------------------------------------------------------------- write ---
static const char *title_of(const struct prog *p)
{
    const char *id = suspend_key(p), *dot = strrchr(id, '.');
    return dot && dot[1] ? dot + 1 : id;
}

int suspend_persist(struct prog *p)
{
    if (appthreads_owned(p)) return -1;
    if (!storage_mounted() || p->card_gone) return -1;
    if (p->slot != SLOT_GAME) return -1;
    if (liverun_settle(p)) return -1;                // agent D: running under the dashboard: frozen first (told, sound shut)
    const char *key = suspend_key(p);
    uint64_t t0 = st_ms();
    char dir[160], path[160], tmp[176];
    snap_dir(dir, sizeof dir, key);
    snap_path(path, sizeof path, key);
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
    if (st_mkdir_p(dir) != FR_OK) { st_log("suspend: can't create %s", dir); return -1; }

    static struct snap_hdr h;                        // static: 512 bytes off the small stack
    memset(&h, 0, sizeof h);
    memcpy(h.magic, SNAP_MAGIC, 8);
    h.version = SNAP_VERSION;
    h.kind = SNAP_KIND_IMAGE;
    h.created_unix = st_wall_time();
    h.frozen_prog_us = p->t_frozen_us;
    memcpy(h.kernel_hash, kernel_hash(), 32);
    if (file_sha256(p->elf_path, h.elf_sha256)) { st_log("suspend: can't read %s", p->elf_path); return -1; }
    saves_digest(p, h.saves_digest);
    snprintf(h.key, sizeof h.key, "%s", key);
    snprintf(h.prog_id, sizeof h.prog_id, "%s", p->id);
    snprintf(h.title, sizeof h.title, "%s", title_of(p));
    h.prog_size = sizeof(struct prog);
    h.abi_major = p->abi_major;
    h.game_version = p->elaunch.size ? p->elaunch.game_version : p->boot.game_version;

    // touched blocks of the slot
    static uint16_t blk[NBLOCKS];
    uint32_t nb = 0;
    for (int i = 0; i < NBLOCKS; i++) if (mmu_track_touched(i)) blk[nb++] = (uint16_t)i;
    h.n_blocks = nb;
    uint64_t bo_bytes = 0;
    for (int i = 0; p->bos && i < PROG_MAX_BOS; i++) if (p->bos[i].handle) bo_bytes += p->bos[i].bo.size;

    memset(&io, 0, sizeof io);
    io.title = "Suspending";
    io.verb = title_of(p);
    io.total = sizeof(struct prog) + (uint64_t)nb * (BLOCK + 4) + bo_bytes;
    io.buf = malloc(IOBUF);
    io.cc = ZSTD_createCCtx();
    if (!io.buf || !io.cc) { io_end(); return -1; }
    ZSTD_CCtx_setParameter(io.cc, ZSTD_c_compressionLevel, ZLEVEL);
    ZSTD_CCtx_setParameter(io.cc, ZSTD_c_checksumFlag, 1);
    if (f_open(&io.f, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { io_end(); st_log("suspend: can't create %s", tmp); return -1; }
    UINT bw;
    int ok = f_write(&io.f, &h, sizeof h, &bw) == FR_OK && bw == sizeof h;
    io.writing = 1;
    panel_last_ms = 0;
    progress();
    // the program record, its memory, then the kernel-side resources
    ok = ok && !snap_put(p, sizeof *p);
    ok = ok && !snap_put(&nb, 4);
    for (uint32_t k = 0; ok && k < nb; k++) {
        uint32_t idx = blk[k];
        ok = !snap_put(&idx, 4) && !snap_put((const void *)(uintptr_t)(GAME_BASE + (uint64_t)idx * BLOCK), BLOCK);
    }
    ok = ok && !abi_snapshot_save(p);
    uint32_t end = SNAP_END;
    ok = ok && !snap_put(&end, 4);
    ok = ok && !compress_some(0, 0, ZSTD_e_end) && !out_flush();
    h.raw_bytes = io.raw;
    h.comp_bytes = io.comp;
    ok = ok && f_lseek(&io.f, 0) == FR_OK && f_write(&io.f, &h, sizeof h, &bw) == FR_OK && bw == sizeof h;
    ok = ok && f_sync(&io.f) == FR_OK;
    f_close(&io.f);
    uint64_t raw = io.raw, comp = io.comp;
    io_end();
    if (ok) {
        f_unlink(path);
        ok = f_rename(tmp, path) == FR_OK;
    }
    latest_dirty();
    if (!ok) {
        f_unlink(tmp);
        panel_off();
        st_log("suspend: writing the snapshot of %s failed", key);
        return -1;
    }
    uint64_t ms = st_ms() - t0;
    // (dbg lines are cut at 64 characters: keep these short)
    st_log("suspend: %s written", title_of(p));
    st_log("susp: %ub+%lluKgpu %lluK->%lluK %llums", nb, (unsigned long long)(bo_bytes >> 10),
           (unsigned long long)(raw >> 10), (unsigned long long)(comp >> 10), (unsigned long long)ms);
    liveview_still_write(key);                       // agent D: where it will resume from, for the dashboard (not fatal)
    artcache_game_suspended(key);                    // no art of its own: the still is kept as its card art too
    int kept = apply_budget(key) == 0;
    panel_off();
    if (!kept) return -1;
    p->persisted = 1;
    return 0;
}

// ------------------------------------------------------------- cloud ---
const uint8_t *suspend_kernel_hash(void) { return kernel_hash(); }

// A snapshot downloaded from the cloud (another console, same kernel build)
// at SUSPEND_DIR/<key>/cloud.pss becomes the game's card snapshot. Checked
// here: the header, the game it belongs to, this kernel build. The rest
// (payload checksum, the game's ELF) is checked when it is resumed.
int suspend_import(const char *key)
{
    if (!storage_mounted()) return -1;
    char cpath[176], path[160];
    snap_dir(cpath, sizeof cpath, key);
    snprintf(cpath + strlen(cpath), sizeof cpath - strlen(cpath), "/" SUSPEND_CLOUD_FILE);
    snap_path(path, sizeof path, key);
    static struct snap_hdr h;
    uint64_t size = 0;
    FILINFO fi;
    if (f_stat(cpath, &fi) != FR_OK) return -1;
    int r = 0;
    if (read_hdr_at(cpath, &h, &size) || strcmp(h.key, key) || h.kind != SNAP_KIND_IMAGE ||
        h.n_blocks > NBLOCKS || size < sizeof h + h.comp_bytes) r = -2;
    else if (!hdr_restorable(&h)) r = -3;
    if (r) {
        f_unlink(cpath);
        st_log("suspend: the downloaded snapshot of %s is %s", key, r == -3 ? "from another kernel build" : "damaged");
        return r;
    }
    f_unlink(path);
    if (f_rename(cpath, path) != FR_OK) { st_log("suspend: can't move the download of %s", key); return -2; }
    liveview_still_delete(key);                      // agent D: a still of this console's older suspend is not this one
    latest_dirty();
    st_log("suspend: imported %s (%llu KB)", key, (unsigned long long)(size >> 10));
    return apply_budget(key) == 0 ? 0 : -4;
}

// ------------------------------------------------------------ restore ---
static int restore_fail(struct prog *p, char *err, size_t es, const char *msg, int code)
{
    snprintf(err, es, "%s", msg);
    st_log("suspend: restore failed: %s", msg);
    if (p->fds || p->bos) abi_teardown(p);
    memset(p, 0, sizeof *p);
    io_end();
    panel_off();
    return code;
}

int suspend_restore(struct prog *p, const char *key, char *err, size_t es)
{
    static struct snap_hdr h;
    uint64_t t0 = st_ms();
    if (!storage_mounted()) return restore_fail(p, err, es, "no card", -1);
    if (read_hdr(key, &h, 0)) return restore_fail(p, err, es, "no snapshot", -1);
    if (!hdr_restorable(&h)) return restore_fail(p, err, es, "snapshot from another kernel build", -2);
    if (h.n_blocks > NBLOCKS) return restore_fail(p, err, es, "bad snapshot", -2);

    static struct prog np;                           // the record, checked before it goes live
    memset(&io, 0, sizeof io);
    io.title = "Resuming";
    io.verb = h.title;
    io.total = h.raw_bytes;
    io.buf = malloc(IOBUF);
    io.dc = ZSTD_createDCtx();
    char path[160];
    snap_path(path, sizeof path, key);
    if (!io.buf || !io.dc || f_open(&io.f, path, FA_READ) != FR_OK || f_lseek(&io.f, sizeof h) != FR_OK)
        return restore_fail(p, err, es, "can't read the snapshot", -1);
    panel_last_ms = 0;
    progress();
    if (snap_get(&np, sizeof np)) return restore_fail(p, err, es, "snapshot damaged", -2);
    if (np.slot != SLOT_GAME || np.base != GAME_BASE || strcmp(suspend_key(&np), key))
        return restore_fail(p, err, es, "snapshot does not match", -2);
    uint8_t es256[32];
    if (file_sha256(np.elf_path, es256) || memcmp(es256, h.elf_sha256, 32))
        return restore_fail(p, err, es, "the game or engine changed since the suspend", -3);
    uint8_t sd[32];
    saves_digest(&np, sd);
    if (memcmp(sd, h.saves_digest, 32))
        st_log("suspend: the saves of %s changed since the suspend (resuming anyway)", key);

    // memory: the slot's touch map starts empty, and every block written
    // here is marked by its first access (mmu.c)
    mmu_track_reset();
    uint32_t nb;
    if (snap_get(&nb, 4) || nb != h.n_blocks) return restore_fail(p, err, es, "snapshot damaged", -2);
    for (uint32_t k = 0; k < nb; k++) {
        uint32_t idx;
        if (snap_get(&idx, 4) || idx >= NBLOCKS ||
            snap_get((void *)(uintptr_t)(GAME_BASE + (uint64_t)idx * BLOCK), BLOCK))
            return restore_fail(p, err, es, "snapshot damaged", -2);
    }
    // the record goes live; then the kernel-side resources it names
    memcpy(p, &np, sizeof *p);
    p->state = PROG_FREE;
    p->ret = 0;
    p->fds = 0; p->bos = 0; p->ov = 0; p->emanifest = 0;
    p->suspend_req = p->kill_req = 0;
    p->quit_deadline = 0;
    p->susp_phase = 0;
    p->card_gone = 0;
    p->card_gen = storage_generation();
    p->job_running = 0;
    int r = abi_snapshot_load(p);
    if (r) return restore_fail(p, err, es, r == -2 ? "GPU memory in use" : "snapshot damaged", r == -2 ? SUSPEND_E_GPU_IN_USE : -2);
    uint32_t end;
    if (snap_get(&end, 4) || end != SNAP_END || snap_get_end()) return restore_fail(p, err, es, "snapshot damaged", -2);
    cache_sync_code((const void *)(uintptr_t)p->base, p->image_size);
    // time continues from the freeze; RESUMED says how long it was away
    uint64_t now = abi_prog_time_us(0);
    p->t_off_us = (int64_t)h.frozen_prog_us - (int64_t)now;
    int64_t wall = st_wall_time();
    int64_t away = h.created_unix && wall > h.created_unix ? (wall - h.created_unix) * 1000000 : 0;
    p->resumed_value = away > 0x7FFFFFFF ? 0x7FFFFFFF : (int32_t)away;
    p->persisted = 1;
    p->state = PROG_SUSPENDED;
    uint64_t comp = io.comp;
    io_end();
    panel_off();
    st_log("suspend: %s restored", h.title);
    st_log("susp: %ub %lluK read in %llums", nb, (unsigned long long)(comp >> 10), (unsigned long long)(st_ms() - t0));
    return 0;
}
