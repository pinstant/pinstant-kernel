// GPL-2.0-or-later. liveview.c against a folder standing in for the card:
// capture, the still beside the snapshot, atomic write, deletion, damage,
// "reboot" and "another kernel" (nothing here knows the kernel build). Agent D.
#include "liveview.h"
#include "still.h"
#include "suspend.h"
#include "appplane.h"
#include "artcache.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void liveview_test_reset(void);
#define PIN_E_NOENT (-4)
#define PIN_E_IO    (-7)
#define PIN_E_NOSPC (-8)

// ------------------------------------------------------------- fakes ---
static const char *root;
static int mounted = 1, fail_write, fail_rename, planes = 1, cleans;
static uint32_t shade;                    // what the "game" shows
static int64_t now = 1796000000;

// a game that ran under the dashboard: its own planes, not the main ones
static int given_planes;
unsigned hvs_compose_planes(void *dst, unsigned w, unsigned h, unsigned stride, const struct app_plane_hw *p, int n)
{
    assert(w == LIVEVIEW_FRAME_W && h == LIVEVIEW_FRAME_H && stride == w * 4 && p && n > 0);
    given_planes = n;
    uint32_t *q = dst;
    for (unsigned i = 0; i < w * h; i++) q[i] = 0xFF00C0DEu + (shade & 255);
    return (unsigned)n;
}

unsigned hvs_hold_compose(void *dst, unsigned w, unsigned h, unsigned stride)
{
    assert(w == LIVEVIEW_FRAME_W && h == LIVEVIEW_FRAME_H && stride == w * 4);
    if (!planes) return 0;                // must leave dst alone
    uint32_t *p = dst;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++)
            p[y * w + x] = 0xAB000000u | ((shade + x / 2) & 255) << 16 | ((y / 2) & 255) << 8 | (shade & 255);
    return (unsigned)planes;
}
void dcache_clean_range(const void *p, unsigned long n) { assert(p && n); cleans++; }
int64_t st_wall_time(void) { return now; }
void st_log(const char *fmt, ...) { (void)fmt; }

static void host(char *o, size_t n, const char *path) { snprintf(o, n, "%s%s", root, path); }
int lvio_ready(void) { return mounted; }
int lvio_exists(const char *path) { char h[512]; struct stat st; host(h, sizeof h, path); return stat(h, &st) == 0 && S_ISREG(st.st_mode); }
int lvio_unlink(const char *path)
{
    char h[512], t[540];
    host(h, sizeof h, path);
    snprintf(t, sizeof t, "%s.pin-tmp", h);
    unlink(t);
    return unlink(h) == 0 ? 0 : -1;
}
int lvio_write_atomic(const char *path, const void *head, size_t hn, const void *body, size_t bn)
{
    char h[512], t[540];
    host(h, sizeof h, path);
    snprintf(t, sizeof t, "%s.pin-tmp", h);
    FILE *f = fopen(t, "wb");
    if (!f) return -1;
    int ok = fwrite(head, 1, hn, f) == hn;
    if (fail_write) { fwrite(body, 1, bn / 2, f); ok = 0; }          // the card fills up half way
    else ok = ok && fwrite(body, 1, bn, f) == bn;
    fclose(f);
    if (ok && fail_rename) ok = 0;
    if (ok) { unlink(h); ok = rename(t, h) == 0; }
    if (!ok) unlink(t);
    return ok ? 0 : -1;
}
int lvio_read_all(const char *path, size_t max, uint8_t **buf, size_t *n)
{
    char h[512];
    host(h, sizeof h, path);
    FILE *f = fopen(h, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size > 0 && (size_t)size <= max ? malloc((size_t)size) : 0;
    int ok = b && fread(b, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    if (!ok) { free(b); return -1; }
    *buf = b; *n = (size_t)size;
    return 0;
}

// ------------------------------------------------------------ helpers ---
static void game_dir(const char *key)
{
    char d[512];
    snprintf(d, sizeof d, "%s" SUSPEND_DIR, root); mkdir(d, 0777);
    snprintf(d, sizeof d, "%s" SUSPEND_DIR "/%s", root, key); mkdir(d, 0777);
}
static void still_file(char *o, size_t n, const char *key) { snprintf(o, n, "%s" SUSPEND_DIR "/%s/" STILL_FILE, root, key); }
static int on_card(const char *key) { char p[512]; struct stat st; still_file(p, sizeof p, key); return stat(p, &st) == 0; }
static int tmp_left(const char *key) { char p[512], t[540]; struct stat st; still_file(p, sizeof p, key); snprintf(t, sizeof t, "%s.pin-tmp", p); return stat(t, &st) == 0; }
static uint32_t expect_px(uint32_t sh, unsigned x, unsigned y) { return 0xFF000000u | ((sh + x) & 255) << 16 | (y & 255) << 8 | (sh & 255); }
static uint32_t *px;
static void check_pixels(uint32_t sh)
{
    for (unsigned y = 0; y < STILL_H_PX; y += 7)
        for (unsigned x = 0; x < STILL_W; x += 5) assert(px[y * STILL_W + x] == expect_px(sh, x, y));
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    root = argv[1];
    mkdir(root, 0777);
    { char d[512]; snprintf(d, sizeof d, "%s/pinstant", root); mkdir(d, 0777); }
    px = malloc(STILL_W * STILL_H_PX * 4);
    struct pin_live_still si;
    const char *A = "org.test.alpha", *B = "org.test.beta";
    game_dir(A); game_dir(B);

    // nothing yet
    assert(!liveview_still_exists(A) && liveview_still_read(A, px, 1 << 20, &si) == PIN_E_NOENT);
    assert(liveview_still_write(A) == -1 && !on_card(A));
    assert(!liveview_frame(A, 0, 0) && !liveview_key()[0]);

    // freeze A: frame + still in memory, nothing on the card until a snapshot is written
    shade = 10;
    liveview_capture(A, 1);
    assert(cleans == 1 && !strcmp(liveview_key(), A));
    unsigned fw, fh;
    const uint32_t *fr = liveview_frame(A, &fw, &fh);
    assert(fr && fw == 1920 && fh == 1080 && (fr[0] >> 24) == 0xAB && !liveview_frame(B, 0, 0));
    assert(liveview_still_exists(A) && !on_card(A));
    memset(&si, 0, sizeof si); si.size = sizeof si;
    assert(liveview_still_read(A, 0, 0, &si) == 0 && si.width == 960 && si.height == 540 && si.stride == 3840);
    assert(si.flags == PIN_LIVE_STILL_MEMORY && si.created_unix_us == now * 1000000LL && si.size == sizeof si);
    assert(liveview_still_read(A, px, 960 * 540 * 4 - 1, &si) == PIN_E_NOSPC);
    assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == 0);
    check_pixels(10);
    struct pin_live_still small = { .size = 12 };           // an older, shorter caller struct
    assert(liveview_still_read(A, 0, 0, &small) == 0 && small.size == 12 && small.width == 960 && small.stride == 0);

    // the snapshot reaches the card: the still goes beside it, atomically
    assert(liveview_still_write(A) == 0 && on_card(A) && !tmp_left(A));
    { char p[512]; struct stat st; still_file(p, sizeof p, A); stat(p, &st);
      assert(st.st_size > 64 && st.st_size < 960 * 540 * 4);   // compressed
      FILE *f = fopen(p, "rb"); struct still_hdr h; assert(fread(&h, 1, sizeof h, f) == sizeof h); fclose(f);
      assert(still_hdr_check(&h, (uint64_t)st.st_size) == 0 && h.codec == STILL_CODEC_ZSTD && h.created_unix == now &&
             h.src_width == 1920 && h.src_height == 1080); }

    // "reboot" (and, as far as this file is concerned, "another kernel"): the card's copy reads back
    liveview_test_reset();
    assert(!liveview_frame(A, 0, 0) && liveview_still_exists(A));
    memset(px, 0, 960 * 540 * 4); memset(&si, 0, sizeof si); si.size = sizeof si;
    assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == 0 && si.flags == 0 && si.created_unix_us == now * 1000000LL);
    check_pixels(10);
    // resume from the card: the cover is the still, then nothing rewrites the file
    const void *cp; unsigned cw, ch;
    assert(liveview_cover(A, &cp, &cw, &ch) == 1 && cw == 960 && ch == 540 && ((const uint32_t *)cp)[0] == expect_px(10, 0, 0));
    assert(!liveview_cover(B, &cp, &cw, &ch));              // B has none: the launch art is used
    assert(liveview_cover(A, &cp, &cw, &ch) == 1);
    assert(liveview_still_write(A) == 0 && on_card(A));

    // freeze A again later, another picture; a failed write must not leave the old picture or a temp file
    shade = 77; now += 100;
    liveview_capture(A, 1);
    assert(liveview_cover(A, &cp, &cw, &ch) == 1 && cw == 1920 && ch == 1080);   // in memory: the full frame
    fail_write = 1;
    assert(liveview_still_write(A) == -1 && !on_card(A) && !tmp_left(A));
    fail_write = 0; fail_rename = 1;
    assert(liveview_still_write(A) == -1 && !on_card(A) && !tmp_left(A));
    fail_rename = 0;
    assert(liveview_still_exists(A));                       // memory still has it
    assert(liveview_still_write(A) == 0 && on_card(A));
    liveview_test_reset();
    assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == 0);
    check_pixels(77);

    // B freezes without a picture of its own (video planes): A's memory copy goes, A's file stays; B gets none
    shade = 5; planes = 1;
    liveview_capture(A, 1);
    planes = 0;
    liveview_capture(B, 1);
    assert(!liveview_frame(A, 0, 0) && !liveview_frame(B, 0, 0) && on_card(A));
    assert(liveview_still_write(B) == -1 && !on_card(B));
    // B frozen behind its launch cover (does not own the screen): no compose, nothing held
    planes = 1;
    liveview_capture(B, 0);
    assert(!liveview_frame(B, 0, 0) && !liveview_still_exists(B));
    // the same game frozen again behind its cover keeps what it had
    liveview_capture(B, 1);
    assert(liveview_frame(B, 0, 0));
    liveview_capture(B, 0);
    assert(liveview_frame(B, 0, 0) && liveview_still_exists(B));
    assert(liveview_still_write(B) == 0 && on_card(B));
    // a stale still is removed when the new freeze has none to write
    planes = 0;
    liveview_capture(B, 1);
    assert(liveview_still_write(B) == -1 && !on_card(B));
    planes = 1;

    // Quit game / the game ended: file and memory go
    liveview_capture(A, 1);
    assert(liveview_still_write(A) == 0);
    liveview_still_delete(A);
    assert(!on_card(A) && !liveview_still_exists(A) && !liveview_frame(A, 0, 0));
    liveview_still_delete(A);                               // twice is fine
    liveview_still_delete("");

    // damage: a flipped byte, a truncated file, a foreign file - refused and removed, never shown
    for (int kind = 0; kind < 3; kind++) {
        shade = 33;
        liveview_capture(A, 1);
        assert(liveview_still_write(A) == 0);
        liveview_test_reset();
        char p[512]; still_file(p, sizeof p, A);
        struct stat st; stat(p, &st);
        if (kind == 0) { FILE *f = fopen(p, "r+b"); fseek(f, st.st_size / 2, SEEK_SET); int c = fgetc(f); fseek(f, st.st_size / 2, SEEK_SET); fputc(c ^ 0x40, f); fclose(f); }
        if (kind == 1) assert(truncate(p, st.st_size - 10) == 0);
        if (kind == 2) { FILE *f = fopen(p, "wb"); fputs("not a still at all, but long enough to read a header from, really it is.", f); fclose(f); }
        assert(liveview_still_exists(A));                   // the file is there...
        assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == PIN_E_IO);   // ...but is not shown
        assert(!on_card(A) && !liveview_still_exists(A));
        assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == PIN_E_NOENT);
    }
    // a good still of another size (640x360, an earlier kernel's): not shown, and not removed
    {
        liveview_test_reset();
        char p[512]; still_file(p, sizeof p, A);
        static uint32_t small[640 * 360];
        memset(small, 0x55, sizeof small);
        struct still_hdr oh;
        still_hdr_fill(&oh, 640, 360, STILL_CODEC_RAW, sizeof small, still_sum(small, sizeof small), 1920, 1080, 0);
        FILE *f = fopen(p, "wb"); assert(f); fwrite(&oh, sizeof oh, 1, f); fwrite(small, sizeof small, 1, f); fclose(f);
        assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == PIN_E_NOENT && on_card(A));
        shade = 34; liveview_capture(A, 1);
        assert(liveview_still_write(A) == 0);               // the next suspend replaces it
        liveview_test_reset();
        assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == 0 && si.width == 960);
        liveview_still_delete(A);
    }
    // the same through the resume cover
    liveview_capture(A, 1);
    assert(liveview_still_write(A) == 0);
    liveview_test_reset();
    { char p[512]; still_file(p, sizeof p, A); struct stat st; stat(p, &st); assert(truncate(p, st.st_size / 2) == 0); }
    assert(!liveview_cover(A, &cp, &cw, &ch) && !on_card(A));

    // no card: nothing is written, memory still answers
    liveview_capture(A, 1);
    mounted = 0;
    assert(liveview_still_write(A) == -1 && liveview_still_exists(A));
    assert(liveview_still_read(A, px, 960 * 540 * 4, &si) == 0);
    assert(liveview_still_read(B, px, 960 * 540 * 4, &si) == PIN_E_NOENT);
    mounted = 1;
    assert(!on_card(A));

    // a game that ran under the dashboard freezes: the picture comes from its
    // own planes (never the main planes: those are the dashboard's)
    {
        struct app_plane_hw two[2];
        memset(two, 0, sizeof two);
        liveview_test_reset();
        shade = 7; planes = 0;                       // the main planes hold nothing of it
        liveview_capture_planes(B, two, 2);
        assert(given_planes == 2 && !strcmp(liveview_key(), B) && liveview_frame(B, &cw, &ch) && liveview_still_exists(B));
        assert(liveview_still_read(B, px, 960 * 540 * 4, &si) == 0 && (si.flags & PIN_LIVE_STILL_MEMORY));
        assert(px[0] == 0xFF00C0DEu + 7);
        // it showed nothing of its own at the freeze (video only): an older picture would lie, so none is held
        liveview_capture_planes(B, two, 0);
        assert(!liveview_frame(B, &cw, &ch));
        liveview_capture_planes(B, two, 1);
        liveview_capture_planes(A, two, 0);
        assert(!liveview_frame(B, &cw, &ch) && !liveview_frame(A, &cw, &ch));
        planes = 1;
    }

    {   // auto-art: a clean quit is halved into the caller's buffer; the kept picture reads like a still
        const char *C = "org.test.gamma";
        uint32_t *small = malloc(STILL_W * STILL_H_PX * 4);
        shade = 33; planes = 1;
        liveview_capture(A, 1);                      // a held frame of A ...
        assert(liveview_grab_small(small) == 1);     // ... the quit's compose reuses frame[]: nobody's any more
        assert(!liveview_frame(A, 0, 0) && (small[0] & 0xFF) == 33 && (small[0] >> 24) == 0xFF);
        planes = 0; assert(liveview_grab_small(small) == 0); planes = 1;
        memset(&si, 0, sizeof si); si.size = sizeof si;
        assert(liveview_art_read(C, 0, 0, &si) == PIN_E_NOENT);
        // the art cache file, in the still format (artcache.c writes it)
        char d[512], f[600];
        snprintf(d, sizeof d, "%s" ARTCACHE_DIR, root); mkdir(d, 0777);
        snprintf(d, sizeof d, "%s" ARTCACHE_DIR "/%s", root, C); mkdir(d, 0777);
        snprintf(f, sizeof f, "%s/" ARTCACHE_FILE, d);
        struct still_hdr h;
        still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_RAW, STILL_W * STILL_H_PX * 4, still_sum(small, STILL_W * STILL_H_PX * 4), 1920, 1080, 1797000000);
        FILE *o = fopen(f, "wb"); assert(o);
        fwrite(&h, 1, sizeof h, o); fwrite(small, 1, STILL_W * STILL_H_PX * 4, o); fclose(o);
        assert(liveview_art_read(C, 0, 0, &si) == 0 && si.width == 960 && si.height == 540);
        assert(liveview_art_read(C, px, 100, &si) == PIN_E_NOSPC);
        assert(liveview_art_read(C, px, 960 * 540 * 4, &si) == 0 && !memcmp(px, small, 960 * 540 * 4));
        assert(si.created_unix_us == 1797000000LL * 1000000LL && !(si.flags & PIN_LIVE_STILL_MEMORY));
        assert(liveview_still_read(C, px, 960 * 540 * 4, &si) == PIN_E_NOENT);   // not a suspend still
        o = fopen(f, "r+b"); assert(o); fseek(o, 200, SEEK_SET); fputc(0x5A, o); fclose(o);   // damaged: removed
        assert(liveview_art_read(C, px, 960 * 540 * 4, &si) == PIN_E_IO && liveview_art_read(C, 0, 0, &si) == PIN_E_NOENT);
        free(small);
    }

    free(px);
    puts("Liveview PASS: capture, memory and card stills, atomic write and failures, reboot read-back, resume cover, no-picture freezes, delete, damage, no card, planes of a game under the dashboard, kept card art");
    return 0;
}
