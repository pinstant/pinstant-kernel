// liveview.c - see liveview.h. GPL-2.0-or-later. Agent D.
#include "liveview.h"
#include "still.h"
#include "suspend.h"
#include "artcache.h"                    // the screenshot kept as card art (its path)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../lib/zstd.h"

// ---- what the rest of the kernel gives us (faked in test/liveview_host) ----
// The app's RGB planes as shown now, composited into dst (hvs.c); -> planes used.
unsigned hvs_hold_compose(void *dst, unsigned w, unsigned h, unsigned stride);
unsigned hvs_compose_planes(void *dst, unsigned w, unsigned h, unsigned stride, const struct app_plane_hw *p, int n);
void     dcache_clean_range(const void *p, unsigned long n);
int64_t  st_wall_time(void);
void     st_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// File access. lvio_write_atomic writes head then body to "<path>.pin-tmp",
// syncs, and renames it over path; on any failure the temporary file is
// removed and path is untouched. lvio_read_all mallocs *buf (at most max).
int  lvio_ready(void);
int  lvio_write_atomic(const char *path, const void *head, size_t hn, const void *body, size_t bn);
int  lvio_read_all(const char *path, size_t max, uint8_t **buf, size_t *n);
int  lvio_unlink(const char *path);          // also its ".pin-tmp"
int  lvio_exists(const char *path);

#ifndef PIN_E_NOENT
#define PIN_E_NOENT (-4)
#define PIN_E_IO    (-7)
#define PIN_E_NOSPC (-8)
#endif

// HVS BUS addresses reach only RAM below 1 GB (launch_cover.c), and the
// kernel image has no room for 9 MB more of NOLOAD storage (link.ld's 288 MB
// limit with Quake built in). The frame and the still live in a fixed range
// claimed in PLATFORM_PLAN.md 1a: 0x12C0_0000..0x135F_FFFF (10 MB), ordinary
// cached RAM like .fbmem, not cleared at boot. Nothing else may use it.
#define FRAME_BYTES ((size_t)LIVEVIEW_FRAME_W * LIVEVIEW_FRAME_H * 4)
#define STILL_BYTES ((size_t)STILL_W * STILL_H_PX * 4)
#ifdef LIVEVIEW_HOST
static uint32_t frame_mem[LIVEVIEW_FRAME_W * LIVEVIEW_FRAME_H], still_mem[STILL_W * STILL_H_PX];
#define frame frame_mem
#define still still_mem
#else
#ifndef LIVEVIEW_MEM_ADDR
#define LIVEVIEW_MEM_ADDR 0x12C00000UL
#endif
#define LIVEVIEW_MEM_BYTES 0x00A00000UL
#define frame ((uint32_t *)LIVEVIEW_MEM_ADDR)
#define still ((uint32_t *)(LIVEVIEW_MEM_ADDR + 0x00800000UL))
_Static_assert(FRAME_BYTES <= 0x00800000UL && 0x00800000UL + STILL_BYTES <= LIVEVIEW_MEM_BYTES, "the live view range holds the frame and the still");
#endif

static struct {
    char    key[72];
    int     have_frame;                  // frame[] is this game's last picture, full size
    int     have_still;                  // still[] is its 960x540 copy
    int     still_from_card;             // still[] was read back (no frame): not newer than the file
    int64_t created;                     // unix seconds, 0 unknown
} lv;

static void forget(void) { memset(&lv, 0, sizeof lv); }
static int  is(const char *key) { return key && key[0] && !strcmp(lv.key, key); }
static void still_path(char *o, size_t n, const char *key) { snprintf(o, n, SUSPEND_DIR "/%s/" STILL_FILE, key); }
static void art_path(char *o, size_t n, const char *key) { snprintf(o, n, ARTCACHE_DIR "/%s/" ARTCACHE_FILE, key); }
const char *liveview_key(void) { return lv.have_frame ? lv.key : ""; }

static void capture(const char *key, int owns_display, unsigned n);
void liveview_capture(const char *key, int owns_display)
{
    if (!key || !key[0]) return;
    capture(key, owns_display, owns_display ? hvs_hold_compose(frame, LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, LIVEVIEW_FRAME_W * 4) : 0);
}

void liveview_capture_planes(const char *key, const struct app_plane_hw *planes, int count)
{
    if (!key || !key[0]) return;
    capture(key, 1, count > 0 ? hvs_compose_planes(frame, LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, LIVEVIEW_FRAME_W * 4, planes, count) : 0);
}

static void capture(const char *key, int owns_display, unsigned n)
{
    if (!n) {
        // Nothing of its own to copy. A frame composed above was only the
        // neutral background, so whatever was held of another game is gone;
        // with no compose at all the same game's picture is still right.
        if (owns_display || !is(key)) forget();
        return;
    }
    forget();
    snprintf(lv.key, sizeof lv.key, "%s", key);
    dcache_clean_range(frame, FRAME_BYTES);
    still_downscale(frame, LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, LIVEVIEW_FRAME_W * 4, still, STILL_W, STILL_H_PX);
    lv.have_frame = lv.have_still = 1;
    lv.created = st_wall_time();
}

// artcache.c: a clean quit. frame[] is the composition buffer here too; a
// frame held from before is nobody's after this (only one game runs).
int liveview_grab_small(uint32_t *dst)
{
    unsigned n = hvs_hold_compose(frame, LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, LIVEVIEW_FRAME_W * 4);
    lv.have_frame = 0;
    if (!n || !dst) return 0;
    still_downscale(frame, LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, LIVEVIEW_FRAME_W * 4, dst, STILL_W, STILL_H_PX);
    return 1;
}

int liveview_still_write(const char *key)
{
    if (!key || !key[0] || !lvio_ready()) return -1;
    char path[200];
    still_path(path, sizeof path, key);
    if (!is(key) || !lv.have_still) { lvio_unlink(path); return -1; }
    if (lv.still_from_card) return 0;                // it is the file
    struct still_hdr h;
    size_t cap = ZSTD_compressBound(STILL_BYTES);
    uint8_t *z = malloc(cap);
    size_t zn = z ? ZSTD_compress(z, cap, still, STILL_BYTES, 1) : 0;
    int r;
    if (z && !ZSTD_isError(zn) && zn < STILL_BYTES) {
        still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_ZSTD, (uint32_t)zn, still_sum(still, STILL_BYTES),
                       LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, lv.created);
        r = lvio_write_atomic(path, &h, sizeof h, z, zn);
    } else {                                         // no memory for the compressor, or noise: store it plain
        still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_RAW, STILL_BYTES, still_sum(still, STILL_BYTES),
                       LIVEVIEW_FRAME_W, LIVEVIEW_FRAME_H, lv.created);
        r = lvio_write_atomic(path, &h, sizeof h, still, STILL_BYTES);
    }
    free(z);
    if (r) {
        // The old file shows an older moment than the snapshot just written.
        lvio_unlink(path);
        st_log("liveview: the still of %s was not written", key);
        return -1;
    }
    return 0;
}

void liveview_still_delete(const char *key)
{
    if (!key || !key[0]) return;
    if (is(key)) forget();
    if (!lvio_ready()) return;
    char path[200];
    still_path(path, sizeof path, key);
    lvio_unlink(path);
}

// The card's still of `key` into dst (STILL_W x STILL_H_PX only: the one
// size this kernel writes). 0, PIN_E_NOENT, PIN_E_IO (removed).
static int load_path(const char *key, const char *path, uint32_t *dst, struct still_hdr *h);
static int load_card(const char *key, uint32_t *dst, struct still_hdr *h)
{
    char path[200];
    still_path(path, sizeof path, key);
    return load_path(key, path, dst, h);
}
static int load_path(const char *key, const char *path, uint32_t *dst, struct still_hdr *h)
{
    if (!lvio_ready() || !lvio_exists(path)) return PIN_E_NOENT;
    uint8_t *b = 0;
    size_t n = 0;
    int ok = lvio_read_all(path, sizeof *h + STILL_BYTES + (STILL_BYTES >> 3) + 4096, &b, &n) == 0 && n >= sizeof *h;
    if (ok) {
        memcpy(h, b, sizeof *h);
        ok = still_hdr_check(h, n) == 0;
        if (ok && (h->width != STILL_W || h->height != STILL_H_PX)) {   // a good still of another size (another
            free(b);                                                     // kernel's): not ours to show or remove;
            return PIN_E_NOENT;                                          // the next suspend replaces it
        }
    }
    if (ok) {
        const uint8_t *data = b + h->hdr_bytes;
        if (h->codec == STILL_CODEC_RAW) memcpy(dst, data, h->raw_bytes);
        else {
            size_t r = ZSTD_decompress(dst, h->raw_bytes, data, h->data_bytes);
            ok = !ZSTD_isError(r) && r == h->raw_bytes;
        }
        ok = ok && still_sum(dst, h->raw_bytes) == h->raw_sum;
    }
    free(b);
    if (!ok) {
        st_log("liveview: %s (%s) is damaged: removed", path, key);
        lvio_unlink(path);
        return PIN_E_IO;
    }
    return 0;
}

int liveview_still_exists(const char *key)
{
    if (!key || !key[0]) return 0;
    if (is(key) && lv.have_still) return 1;
    char path[200];
    still_path(path, sizeof path, key);
    return lvio_ready() && lvio_exists(path);
}

static void fill_out(struct pin_live_still *out, uint32_t flags, int64_t created)
{
    if (!out) return;
    struct pin_live_still t;
    uint32_t want = out->size;
    memset(&t, 0, sizeof t);
    t.width = STILL_W; t.height = STILL_H_PX; t.stride = STILL_W * 4;
    t.flags = flags;
    t.created_unix_us = created * 1000000LL;
    if (!want || want > sizeof t) want = sizeof t;
    t.size = want;
    memcpy(out, &t, want);
}

int liveview_still_read(const char *key, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out)
{
    if (!key || !key[0]) return PIN_E_NOENT;
    if (is(key) && lv.have_still) {                  // the newest: taken at the last freeze
        fill_out(out, lv.still_from_card ? 0 : PIN_LIVE_STILL_MEMORY, lv.created);
        if (!xrgb && !cap_bytes) return 0;
        if (cap_bytes < STILL_BYTES) return PIN_E_NOSPC;
        memcpy(xrgb, still, STILL_BYTES);
        return 0;
    }
    if (!liveview_still_exists(key)) return PIN_E_NOENT;
    if (!xrgb && !cap_bytes) { fill_out(out, 0, 0); return 0; }   // the size only: the file is checked when read
    if (cap_bytes < STILL_BYTES) { fill_out(out, 0, 0); return PIN_E_NOSPC; }
    struct still_hdr h;
    int r = load_card(key, xrgb, &h);
    if (r) return r;
    fill_out(out, 0, h.created_unix);
    return 0;
}

int liveview_art_read(const char *key, void *xrgb, uint32_t cap_bytes, struct pin_live_still *out)
{
    if (!key || !key[0] || !lvio_ready()) return PIN_E_NOENT;
    char path[200];
    art_path(path, sizeof path, key);
    if (!lvio_exists(path)) return PIN_E_NOENT;
    if (!xrgb && !cap_bytes) { fill_out(out, 0, 0); return 0; }
    if (cap_bytes < STILL_BYTES) { fill_out(out, 0, 0); return PIN_E_NOSPC; }
    struct still_hdr h;
    int r = load_path(key, path, xrgb, &h);
    if (r) return r;
    fill_out(out, 0, h.created_unix);
    return 0;
}

int liveview_cover(const char *key, const void **px, unsigned *w, unsigned *h)
{
    if (!key || !key[0]) return 0;
    if (is(key) && lv.have_frame) { *px = frame; *w = LIVEVIEW_FRAME_W; *h = LIVEVIEW_FRAME_H; return 1; }
    if (!(is(key) && lv.have_still)) {
        struct still_hdr hd;
        int r = load_card(key, still, &hd);
        if (r) {
            if (r != PIN_E_NOENT) lv.have_still = 0;  // still[] was written over: it is nobody's now
            return 0;
        }
        forget();
        snprintf(lv.key, sizeof lv.key, "%s", key);
        lv.have_still = lv.still_from_card = 1;
        lv.created = hd.created_unix;
        dcache_clean_range(still, STILL_BYTES);
    }
    *px = still; *w = STILL_W; *h = STILL_H_PX;
    return 1;
}

#ifdef LIVEVIEW_HOST
void liveview_test_reset(void) { forget(); memset(still, 0, STILL_BYTES); memset(frame, 0, FRAME_BYTES); }   // "a reboot"
#endif

const void *liveview_frame(const char *key, unsigned *w, unsigned *h)
{
    if (!is(key) || !lv.have_frame) return 0;
    if (w) *w = LIVEVIEW_FRAME_W;
    if (h) *h = LIVEVIEW_FRAME_H;
    return frame;
}

// --------------------------------------------------------------- FatFs ---
#ifndef LIVEVIEW_HOST
#include "storage_int.h"
#include "storage.h"
int lvio_ready(void) { return storage_mounted(); }
int lvio_exists(const char *path) { FILINFO fi; return f_stat(path, &fi) == FR_OK && !(fi.fattrib & AM_DIR); }
int lvio_unlink(const char *path)
{
    char tmp[220];
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
    f_unlink(tmp);
    return f_unlink(path) == FR_OK ? 0 : -1;
}
int lvio_write_atomic(const char *path, const void *head, size_t hn, const void *body, size_t bn)
{
    char tmp[220];
    FIL f;
    UINT bw;
    snprintf(tmp, sizeof tmp, "%s.pin-tmp", path);
    if (f_open(&f, tmp, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return -1;
    int ok = f_write(&f, head, (UINT)hn, &bw) == FR_OK && bw == hn;
    ok = ok && f_write(&f, body, (UINT)bn, &bw) == FR_OK && bw == bn;
    ok = ok && f_sync(&f) == FR_OK;
    f_close(&f);
    if (ok) { f_unlink(path); ok = f_rename(tmp, path) == FR_OK; }
    if (!ok) f_unlink(tmp);
    return ok ? 0 : -1;
}
int lvio_read_all(const char *path, size_t max, uint8_t **buf, size_t *n)
{
    FIL f;
    UINT br;
    if (f_open(&f, path, FA_READ) != FR_OK) return -1;
    uint64_t size = f_size(&f);
    uint8_t *b = size && size <= max ? malloc((size_t)size) : 0;
    int ok = b && f_read(&f, b, (UINT)size, &br) == FR_OK && br == size;
    f_close(&f);
    if (!ok) { free(b); return -1; }
    *buf = b; *n = (size_t)size;
    return 0;
}
#endif
