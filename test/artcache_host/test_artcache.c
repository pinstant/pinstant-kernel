// test_artcache.c - host test of the screenshot kept as card art
// (src/kernel/artcache.c) over FatFs on an in-memory card. GPL-2.0-or-later.
//
//   plain frames (black, flat, a soft gradient) are refused, a picture is kept
//   a clean quit of a game without art: one file, the still format, the pixels
//   a game with art of its own, or not on screen: nothing
//   the first good picture stays (a later quit does not replace it)
//   a suspend keeps its still; uninstall removes the file and a queued job
//   the quit itself does no card I/O beyond one stat (the rest is the chore)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include "../../src/fatfs/ff.h"
#include "../../src/fatfs/diskio.h"
#include "../../src/kernel/artcache.h"
#include "../../src/kernel/still.h"
#include "../../src/kernel/pin_live_view.h"
#include "../../src/lib/zstd.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define SECS (64u * 2048u)                // 64 MB
static uint8_t *img;
static unsigned long n_rd, n_wr;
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
DWORD get_fattime(void) { return (DWORD)(46 << 25) | (12 << 21) | (12 << 16); }
void *ff_memalloc(UINT n) { return malloc(n); }
void ff_memfree(void *p) { free(p); }

// ---- the kernel calls artcache.c uses ----
static int mounted = 1, has_art, on_screen = 1;
static uint64_t now_ms;
static uint32_t screen[STILL_W * STILL_H_PX];     // what liveview_grab_small "composes"
int storage_mounted(void) { return mounted; }
uint64_t st_ms(void) { return now_ms; }
int64_t st_wall_time(void) { return 1797000000; }
void st_log(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("  log: "); vprintf(fmt, a); printf("\n"); va_end(a); }
int games_has_own_art(const char *key) { (void)key; return has_art; }
int liveview_grab_small(uint32_t *dst) { if (!on_screen) return 0; memcpy(dst, screen, sizeof screen); return 1; }
int liveview_still_read(const char *key, void *xrgb, uint32_t cap, struct pin_live_still *out)
{
    (void)key; (void)out;
    if (cap < sizeof screen) return -8;
    memcpy(xrgb, screen, sizeof screen);
    return 0;
}

static void drain(void) { for (int i = 0; i < 20 && artcache_pending(); i++) { now_ms += 100; artcache_frame(); } }

static void fill_picture(uint32_t seed)
{
    for (unsigned y = 0; y < STILL_H_PX; y++)
        for (unsigned x = 0; x < STILL_W; x++) {
            uint32_t r = (x * 255 / STILL_W + seed) & 255, g = (y * 255 / STILL_H_PX) & 255, b = ((x ^ y) * 7 + seed) & 255;
            screen[y * STILL_W + x] = 0xFF000000u | r << 16 | g << 8 | b;
        }
}
static void fill_flat(uint32_t c) { for (unsigned i = 0; i < STILL_W * STILL_H_PX; i++) screen[i] = c; }

// The file of key: 1 and its pixels in out, else 0.
static int read_kept(const char *key, uint32_t *out, int64_t *created)
{
    char p[200];
    artcache_path(p, sizeof p, key);
    FIL f;
    if (f_open(&f, p, FA_READ) != FR_OK) return 0;
    UINT n = (UINT)f_size(&f), br;
    uint8_t *b = malloc(n);
    int ok = f_read(&f, b, n, &br) == FR_OK && br == n;
    f_close(&f);
    struct still_hdr h;
    memcpy(&h, b, sizeof h);
    ok = ok && still_hdr_check(&h, n) == 0 && h.width == STILL_W && h.height == STILL_H_PX;
    if (ok && h.codec == STILL_CODEC_ZSTD) ok = ZSTD_decompress(out, h.raw_bytes, b + h.hdr_bytes, h.data_bytes) == h.raw_bytes;
    else if (ok) memcpy(out, b + h.hdr_bytes, h.raw_bytes);
    ok = ok && still_sum(out, h.raw_bytes) == h.raw_sum;
    if (created) *created = h.created_unix;
    free(b);
    return ok;
}

int main(void)
{
    static uint32_t got[STILL_W * STILL_H_PX];
    img = calloc(SECS, 512);
    static uint8_t work[1 << 16];
    MKFS_PARM opt = { FM_FAT32, 0, 0, 0, 512 };
    CHECK(f_mkfs("0:", &opt, work, sizeof work) == FR_OK);
    static FATFS fs;
    CHECK(f_mount(&fs, "0:", 1) == FR_OK);

    // ---- plain frames ----
    fill_flat(0xFF000000u);  CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 1);
    fill_flat(0xFF050505u);  CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 1);
    fill_flat(0xFF2050A0u);  CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 1);
    for (unsigned y = 0; y < STILL_H_PX; y++)      // a soft vertical fade: still a loading screen
        for (unsigned x = 0; x < STILL_W; x++) screen[y * STILL_W + x] = 0xFF000000u | (0x30 + y * 12 / STILL_H_PX) * 0x010101u;
    CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 1);
    fill_flat(0xFF000000u);                        // black with a small logo in the middle: a loading screen
    for (unsigned y = 250; y < 290; y++) for (unsigned x = 430; x < 530; x++) screen[y * STILL_W + x] = 0xFFFFFFFFu;
    CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 1);
    fill_picture(0);         CHECK(artcache_plain(screen, STILL_W, STILL_H_PX) == 0);

    // ---- a clean quit of a game without art ----
    fill_picture(10);
    unsigned long r0 = n_rd, w0 = n_wr;
    artcache_game_quit("org.test.noart", 1);
    printf("quit: %lu sectors read, %lu written (the rest is background)\n", n_rd - r0, n_wr - w0);
    CHECK(n_wr == w0);
    CHECK(artcache_pending());
    CHECK(!read_kept("org.test.noart", got, 0));   // nothing yet: the chore writes it
    drain();
    CHECK(!artcache_pending());
    int64_t created = 0;
    CHECK(read_kept("org.test.noart", got, &created));
    CHECK(!memcmp(got, screen, sizeof got));
    CHECK(created == 1797000000);

    // the first stays: a later quit with another picture changes nothing
    fill_picture(99);
    artcache_game_quit("org.test.noart", 1);
    CHECK(!artcache_pending());
    drain();
    CHECK(read_kept("org.test.noart", got, 0));
    fill_picture(10);
    CHECK(!memcmp(got, screen, sizeof got));

    // a game with art of its own; one not on screen; a plain last frame
    has_art = 1; artcache_game_quit("org.test.art", 1); has_art = 0;
    CHECK(!artcache_pending());
    artcache_game_quit("org.test.hidden", 0);
    on_screen = 0; artcache_game_quit("org.test.hidden2", 1); on_screen = 1;
    fill_flat(0xFF000000u); artcache_game_quit("org.test.black", 1);
    CHECK(!artcache_pending());
    drain();
    CHECK(!read_kept("org.test.art", got, 0) && !read_kept("org.test.hidden", got, 0) &&
          !read_kept("org.test.hidden2", got, 0) && !read_kept("org.test.black", got, 0));
    // ids that are not folder names
    fill_picture(3);
    artcache_game_quit("../x", 1); artcache_game_quit("a/b", 1); artcache_game_quit("", 1);
    CHECK(!artcache_pending());

    // ---- a suspend keeps its still ----
    fill_picture(42);
    artcache_game_suspended("org.test.susp");
    CHECK(artcache_pending());
    // a second game while that one is queued: not taken now (next time)
    artcache_game_quit("org.test.later", 1);
    drain();
    CHECK(read_kept("org.test.susp", got, 0) && !memcmp(got, screen, sizeof got));
    CHECK(!read_kept("org.test.later", got, 0));
    artcache_game_quit("org.test.later", 1);
    drain();
    CHECK(read_kept("org.test.later", got, 0));

    // ---- uninstall ----
    artcache_remove("org.test.susp");
    CHECK(!read_kept("org.test.susp", got, 0));
    FILINFO fi;
    CHECK(f_stat(ARTCACHE_DIR "/org.test.susp", &fi) != FR_OK);   // the folder too
    artcache_game_quit("org.test.gone", 1);         // queued, then uninstalled before the write
    CHECK(artcache_pending());
    artcache_remove("org.test.gone");
    CHECK(!artcache_pending());
    drain();
    CHECK(!read_kept("org.test.gone", got, 0));
    artcache_game_quit("org.test.gone", 1);         // half done (packed), then uninstalled
    now_ms += 100; artcache_frame();
    artcache_remove("org.test.gone");
    drain();
    CHECK(!read_kept("org.test.gone", got, 0));

    // ---- no card: nothing ----
    mounted = 0; artcache_game_quit("org.test.nocard", 1); mounted = 1;
    CHECK(!artcache_pending());

    printf(fails ? "artcache host: %d FAILED\n" : "artcache host: all passed\n", fails);
    return fails != 0;
}
