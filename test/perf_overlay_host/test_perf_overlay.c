// test_perf_overlay.c - host test of the performance overlay and the OS
// settings behind it (docs/performance-overlay.md). The production
// perf_overlay.c, os_settings.c, os_settings_store.c and the mini-dash's
// drawing kit run unchanged; the HVS, the clock, the slow sources and the
// system key are fakes that count every call.
//   test_perf_overlay              run the checks
//   test_perf_overlay preview DIR  write every level in every corner as PPM
//   test_perf_overlay bench        time one paint per level (host CPU)
// GPL-2.0-or-later.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sysui_draw.h"
#include "storage_int.h"
#include "devmode.h"

// ---- recorded text (the real su_text still draws) ------------------------------
static char texts[64][64];
static int n_texts;
static int rec_su_text(struct surf *s, const struct sfont *f, int x, int y, const char *t, uint32_t c, int xmax)
{
    assert(x >= 0 && y >= 0 && x < s->w && y < s->h);
    if (n_texts < 64) snprintf(texts[n_texts++], sizeof texts[0], "%s", t);
    return su_text(s, f, x, y, t, c, xmax);
}
static int said(const char *t)
{
    for (int i = 0; i < n_texts; i++) if (!strcmp(texts[i], t)) return 1;
    return 0;
}
#include "../../src/kernel/pin_dynres_abi.h"
#define su_text rec_su_text
#include "../../src/kernel/perf_overlay.c"
#undef su_text

// sysui_draw.c's theme hook: the overlay never uses the dashboard theme.
struct guest_theme;
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t) { (void)mode; (void)accent; (void)t; abort(); }

// ---- fakes -----------------------------------------------------------------------
static uint64_t clock_value = 1, clock_reads;
uint64_t read_cntpct(void) { clock_reads++; return clock_value; }
uint32_t read_cntfrq(void) { return 1000000; }

static unsigned scr_w = 1920, scr_h = 1080, sample_fps = 599;
static unsigned stats_calls, sets, hides, argbs, cleans;
static unsigned long clean_bytes;
static struct { const uint32_t *px; unsigned w, h, pitch; int x, y; } plane;
static const uint32_t *previous;
void hvs_screen_size(unsigned *w, unsigned *h) { *w = scr_w; *h = scr_h; }
void hvs_frame_stats(unsigned *f, unsigned *m) { stats_calls++; *f = sample_fps; *m = 16667; }
static unsigned src_w = 1280, src_h = 720;          // what the program on screen renders
void hvs_main_source(unsigned *w, unsigned *h) { *w = src_w; *h = src_h; }
void hvs_output(struct hvs_output *o) { memset(o, 0, sizeof *o); o->channel = 1; o->out_w = 1920; o->out_h = 1080; }
void hvs_set_overlay_argb(int slot, int on) { assert(slot == 7 && on == 1); argbs++; }
void hvs_set_overlay(int slot, const void *p, unsigned w, unsigned h, unsigned pitch, int x, int y)
{
    assert(slot == 7);
    if (!p) { hides++; plane.px = 0; return; }
    previous = plane.px;
    plane.px = p; plane.w = w; plane.h = h; plane.pitch = pitch; plane.x = x; plane.y = y;
    sets++;
}
void dcache_clean_range(const void *p, unsigned long n) { assert(p && n); cleans++; clean_bytes = n; }

static struct perf_rect obstacle[8];
static int obstacle_on[8], rect_calls;
int hvs_overlay_rect(int i, int *x, int *y, unsigned *w, unsigned *h)
{
    rect_calls++;
    assert(i >= 0 && i < 8 && i != 7);
    if (!obstacle_on[i]) return 0;
    *x = obstacle[i].x; *y = obstacle[i].y; *w = (unsigned)obstacle[i].w; *h = (unsigned)obstacle[i].h;
    return 1;
}

static struct perf_counters fake_counters;
static unsigned counter_calls, temp_calls, throttle_calls, clock_calls[2], hidden_calls;
static uint32_t fake_temp = 54120, fake_throttled, fake_clock[2] = { 1800000000u, 500000000u };
static int fake_hidden;
void perf_src_counters(struct perf_counters *c) { counter_calls++; *c = fake_counters; c->now_us = clock_value; }
uint32_t perf_src_temp_mc(void) { temp_calls++; return fake_temp; }
uint32_t perf_src_throttled(void) { throttle_calls++; return fake_throttled; }
uint32_t perf_src_clock_hz(int v3d) { clock_calls[v3d != 0]++; return fake_clock[v3d != 0]; }
int perf_src_hidden(void) { hidden_calls++; return fake_hidden; }
// The clock governor (docs/performance.md): a minute of Mild heating past the
// back-off, a firmware throttle, then cooling and recovery.
void perf_src_gov(struct perf_gov_view *v)
{
    memset(v, 0, sizeof *v);
    v->have = 1; v->mode = 1; v->state = 4;
    v->arm_lo = 1200; v->arm_hi = 2000; v->v3d_lo = 400; v->v3d_hi = 600; v->back_off_c = 75;
    v->arm_mhz = fake_clock[0] / 1000000u; v->v3d_mhz = fake_clock[1] / 1000000u; v->temp_mc = (int)fake_temp;
}
unsigned perf_src_history(struct perf_hist *out, unsigned max)
{
    unsigned n = max < 150 ? max : 150;
    for (unsigned i = 0; i < n; i++) {
        int t = i < 60 ? 600 + (int)i * 3 : i < 80 ? 780 - (int)(i - 60) : 760 - (int)(i - 80) * 2;
        int a = i < 50 ? 2000 : i < 64 ? 2000 - (int)(i - 50) * 50 : i < 100 ? 1300 : 1300 + (int)(i - 100) * 20;
        if (a > 2000) a = 2000;
        if (t < 600) t = 600;
        out[i].arm = (uint16_t)a;
        out[i].v3d = (uint16_t)(400 + (a - 1200) / 4);
        out[i].temp_dc = (uint16_t)t;
        out[i].marks = (uint8_t)(i >= 50 && i < 64 && (i & 1) ? PERF_HIST_GOV : i == 62 ? PERF_HIST_FW : 0);
        out[i]._pad = 0;
    }
    return n;
}
static unsigned source_calls(void) { return counter_calls + temp_calls + throttle_calls + clock_calls[0] + clock_calls[1]; }
static unsigned firmware_calls(void) { return temp_calls + throttle_calls + clock_calls[0] + clock_calls[1]; }

// The system key: one file in memory.
static char file_text[2048];
static int file_present, mounted = 1, reads, writes, write_fails;
static uint32_t drive_generation = 1;
int sysdrive_mounted(void) { return mounted; }
uint32_t sysdrive_generation(void) { return drive_generation; }
uint64_t st_ms(void) { return clock_value / 1000; }
void *st_read_file(const char *path, size_t max, size_t *len)
{
    assert(!strcmp(path, "1:/system/config/os-settings.json"));
    reads++;
    if (!file_present) return 0;
    size_t n = strlen(file_text);
    if (n > max) return 0;
    char *b = malloc(n + 1);
    memcpy(b, file_text, n + 1);
    *len = n;
    return b;
}
int st_write_atomic(const char *path, const void *data, size_t n)
{
    assert(!strcmp(path, "1:/system/config/os-settings.json"));
    writes++;
    if (write_fails || n >= sizeof file_text) return -1;
    memcpy(file_text, data, n);
    file_text[n] = 0;
    file_present = 1;
    return 0;
}
FRESULT f_mkdir(const TCHAR *p) { (void)p; return FR_OK; }

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void tick(uint64_t us) { clock_value += us; }
static void show(void) { n_texts = 0; tick(500001); perf_overlay_prepare(); }      // a repaint is always due
static int inside_safe_area(void)
{
    return plane.px && plane.x >= PERF_MARGIN_X && plane.y >= PERF_MARGIN_Y &&
           plane.x + (int)plane.w <= (int)scr_w - PERF_MARGIN_X && plane.y + (int)plane.h <= (int)scr_h - PERF_MARGIN_Y;
}
static unsigned count_colour(uint32_t rgb)
{
    unsigned n = 0;
    for (unsigned i = 0; i < plane.w * plane.h; i++) if ((plane.px[i] & 0xffffff) == rgb) n++;
    return n;
}
// Frames like a game that mostly holds 60 fps and sometimes misses.
static void feed_frames(int n)
{
    for (int i = 0; i < n; i++) {
        tick(i % 23 == 22 ? 50000 : i % 7 == 6 ? 33333 : 16667);
        perf_overlay_frame_latched(clock_value);
    }
}
static void settle_sample(void)                    // two full sampler rounds, the counters moving
{
    for (int i = 0; i < 9; i++) {
        tick(250000);
        fake_counters.gpu_us[0] += 25000; fake_counters.gpu_us[1] += 150000; fake_counters.gpu_us[2] += 25000;
        fake_counters.gpu_us[3] += 7500; fake_counters.gpu_jobs += 80;
        fake_counters.vblank_wait_us += 72500; fake_counters.worker_us[0] += 212500; fake_counters.worker_us[1] += 200000;
        // cores 1-3 asleep: the game core only waits for the latch; workers 85 % and 80 % busy;
        // with the foreground on core 3, core 1 sleeps through
        fake_counters.idle_us[1] += fake_counters.fg_core == 1 ? 0 : 250000;
        fake_counters.idle_us[2] += 37500; fake_counters.idle_us[3] += 50000;
        perf_overlay_sample();
    }
}
static void realistic(void)
{
    memset(&fake_counters, 0, sizeof fake_counters);
    fake_counters.gpu_up = 1; fake_counters.workers = 1; fake_counters.sys_busy_pct = 12;
    fake_counters.cores = 1; fake_counters.fg_core = 1;
    fake_counters.pool_used = 182u << 20; fake_counters.pool_size = 454u << 20;
}

// ---- the checks ------------------------------------------------------------------------
static void test_settings_text(void)
{
    struct os_settings s, r;
    char js[1024];
    for (int l = 0; l < PERF_LEVELS; l++)
        for (int c = 0; c < PERF_CORNERS; c++) {
            os_settings_defaults(&s, 0); s.perf_level = l; s.perf_corner = c;
            int n = os_settings_format(&s, js, sizeof js);
            CHECK(n > 0 && (size_t)n == strlen(js));
            os_settings_defaults(&r, 0);
            CHECK(os_settings_parse(js, (size_t)n, &r) == 0 && r.perf_level == l && r.perf_corner == c);
        }
    CHECK(os_settings_format(&s, js, 20) == -1);
    os_settings_defaults(&r, 0);
    CHECK(r.perf_level == PERF_LEVEL_OFF && r.perf_corner == PERF_CORNER_TOP_RIGHT);
    os_settings_defaults(&r, 1);
    CHECK(r.perf_level == PERF_LEVEL_FPS && r.perf_corner == PERF_CORNER_TOP_RIGHT);
    // corrupt: not JSON, truncated, not an object, empty
    static const char *const bad[] = { "", "{", "garbage", "[1,2]", "{\"performance_overlay\":{\"level\":\"fps\"", "\"fps\"" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        r.perf_level = 77; r.perf_corner = 88;
        CHECK(os_settings_parse(bad[i], strlen(bad[i]), &r) == -1 && r.perf_level == 77 && r.perf_corner == 88);
    }
    CHECK(os_settings_parse(0, 0, &r) == -1);
    // valid JSON with unknown or wrong-typed members: those members keep their defaults
    os_settings_defaults(&r, 0);
    const char *odd = "{\"version\":9,\"performance_overlay\":{\"level\":\"ludicrous\",\"corner\":\"bottom-left\",\"x\":1},\"future\":[1]}";
    CHECK(os_settings_parse(odd, strlen(odd), &r) == 0 && r.perf_level == PERF_LEVEL_OFF && r.perf_corner == PERF_CORNER_BOTTOM_LEFT);
    os_settings_defaults(&r, 0);
    const char *typed = "{\"performance_overlay\":{\"level\":3,\"corner\":true}}";
    CHECK(os_settings_parse(typed, strlen(typed), &r) == 0 && r.perf_level == PERF_LEVEL_OFF && r.perf_corner == PERF_CORNER_TOP_RIGHT);
    const char *flat = "{\"performance_overlay\":\"fps\"}";
    CHECK(os_settings_parse(flat, strlen(flat), &r) == 0 && r.perf_level == PERF_LEVEL_OFF);
    // the muffle (docs/audio-filter.md): defaults, a round trip, values out of range, a file without it
    os_settings_defaults(&r, 0);
    CHECK(r.muffle_minidash == 1 && r.muffle_hz == 300 && r.muffle_db == 6 && r.muffle_ramp_ms == 300);
    os_settings_defaults(&s, 0);
    s.muffle_minidash = 0; s.muffle_hz = 600; s.muffle_db = 12; s.muffle_ramp_ms = 500;
    int mn = os_settings_format(&s, js, sizeof js);
    CHECK(mn > 0 && strstr(js, "\"audio_muffle\""));
    CHECK(os_settings_parse(js, (size_t)mn, &r) == 0 && r.muffle_minidash == 0 && r.muffle_hz == 600 && r.muffle_db == 12 && r.muffle_ramp_ms == 500);
    os_settings_defaults(&r, 0);
    const char *wild = "{\"audio_muffle\":{\"minidash\":\"yes\",\"cutoff_hz\":5,\"gain_db\":-99,\"ramp_ms\":900000}}";
    CHECK(os_settings_parse(wild, strlen(wild), &r) == 0 && r.muffle_minidash == 1 &&
          r.muffle_hz >= OS_MUFFLE_HZ_MIN && r.muffle_hz <= OS_MUFFLE_HZ_MAX && r.muffle_db >= 0 && r.muffle_db <= OS_MUFFLE_DB_MAX &&
          r.muffle_ramp_ms >= OS_MUFFLE_RAMP_MIN && r.muffle_ramp_ms <= OS_MUFFLE_RAMP_MAX);
    os_settings_defaults(&r, 0);
    CHECK(os_settings_parse(typed, strlen(typed), &r) == 0 && r.muffle_minidash == 1 && r.muffle_hz == 300 && r.muffle_db == 6 && r.muffle_ramp_ms == 300);
    CHECK(os_settings_set_perf_level(-1) == -1 && os_settings_set_perf_level(PERF_LEVELS) == -1);
    CHECK(os_settings_set_perf_corner(-1) == -1 && os_settings_set_perf_corner(PERF_CORNERS) == -1);
    CHECK(!os_settings_stored());                 // rejected values are not a choice
}

static void test_ring(void)
{
    struct perf_frames f;
    uint32_t mn, avg, mx;
    memset(&f, 0, sizeof f);
    perf_frames_stats(&f, PERF_RING, &mn, &avg, &mx);
    CHECK(!mn && !avg && !mx && perf_frames_at(&f, 0) == 0);
    perf_frames_push(&f, 1000, 1000000);          // the first latch only starts the clock
    CHECK(f.count == 0 && f.last == 1000);
    perf_frames_push(&f, 17667, 1000000);
    CHECK(f.count == 1 && perf_frames_at(&f, 0) == 16667);
    perf_frames_push(&f, 17667, 1000000);         // no time passed: not an interval
    perf_frames_push(&f, 17000, 1000000);         // nor a clock that went back
    CHECK(f.count == 1);
    uint64_t t = 17000;
    for (unsigned i = 1; i <= 300; i++) { t += 1000 + i; perf_frames_push(&f, t, 1000000); }   // wraps twice
    CHECK(f.count == PERF_RING && f.head < PERF_RING);
    for (unsigned i = 0; i < PERF_RING; i++) CHECK(perf_frames_at(&f, i) == 1000 + 300 - i);   // newest first, oldest dropped
    CHECK(perf_frames_at(&f, PERF_RING) == 0);
    perf_frames_stats(&f, PERF_RING, &mn, &avg, &mx);
    CHECK(mn == 1000 + 300 - 127 && mx == 1300 && avg == (mn + mx) / 2);
    perf_frames_stats(&f, 4, &mn, &avg, &mx);
    CHECK(mn == 1297 && mx == 1300);
    { uint32_t newest = perf_frames_at(&f, 0); unsigned had = f.count;
      t += 5000000; perf_frames_push(&f, t, 1000000);                // 5 s without a frame is a pause or a load, not a frame time
      CHECK(perf_frames_at(&f, 0) == newest && f.count == had);
      t += 20000; perf_frames_push(&f, t, 1000000);                  // and the next frame is timed from the one after the gap
      CHECK(perf_frames_at(&f, 0) == 20000);
      perf_frames_break(&f); t += 700000; perf_frames_push(&f, t, 1000000);   // an OS pause: the interval across it is not a frame
      CHECK(perf_frames_at(&f, 0) == 20000);
      t += 16667; perf_frames_push(&f, t, 1000000); CHECK(perf_frames_at(&f, 0) == 16667); }
    t += 54000000ull * 3; perf_frames_push(&f, t * 54, 54000000);    // the Pi's 54 MHz counter
    memset(&f, 0, sizeof f);
    perf_frames_push(&f, 54000000ull * 100, 54000000);
    perf_frames_push(&f, 54000000ull * 100 + 900000, 54000000);
    CHECK(perf_frames_at(&f, 0) == 16666);
    perf_frames_push(&f, 1, 0);                                       // no counter frequency: ignored
    CHECK(f.count == 1);
}

static void test_place(void)
{
    int x, y, w, h;
    for (int level = 1; level < PERF_LEVELS; level++) {
        perf_overlay_size(level, &w, &h);
        CHECK(w > 0 && h > 0 && w * h <= PERF_MAX_PIXELS && w <= PERF_MAX_W);
        for (int c = 0; c < PERF_CORNERS; c++) {
            CHECK(perf_overlay_place(c, w, h, 1920, 1080, 0, 0, &x, &y));
            CHECK(x == (c == PERF_CORNER_TOP_RIGHT || c == PERF_CORNER_BOTTOM_RIGHT ? 1920 - 48 - w : 48));
            CHECK(y == (c >= PERF_CORNER_BOTTOM_LEFT ? 1080 - PERF_MARGIN_Y - h : PERF_MARGIN_Y));
        }
    }
    perf_overlay_size(0, &w, &h);
    CHECK(!w && !h && !perf_overlay_place(0, 0, 0, 1920, 1080, 0, 0, &x, &y));
    perf_overlay_size(PERF_LEVEL_FULL, &w, &h);
    // a toast card in each corner (toast.c: 440 x 116 at a 48 px margin): step past it, gap kept
    struct perf_rect toast = { 1920 - 48 - 440, 48, 440, 116 };
    CHECK(perf_overlay_place(PERF_CORNER_TOP_RIGHT, w, h, 1920, 1080, &toast, 1, &x, &y) && x == 1920 - 48 - w && y == 48 + 116 + PERF_GAP);
    CHECK(perf_overlay_place(PERF_CORNER_TOP_LEFT, w, h, 1920, 1080, &toast, 1, &x, &y) && x == 48 && y == PERF_MARGIN_Y);   // the other side: untouched
    toast = (struct perf_rect){ 48, 1080 - 48 - 116, 440, 116 };
    CHECK(perf_overlay_place(PERF_CORNER_BOTTOM_LEFT, w, h, 1920, 1080, &toast, 1, &x, &y) && y == toast.y - PERF_GAP - h);
    // the mini-dash panel (640 wide, full height, right edge): sit beside it
    struct perf_rect panel = { 1280, 0, 640, 1080 };
    for (int level = 1; level < PERF_LEVELS; level++) {
        perf_overlay_size(level, &w, &h);
        CHECK(perf_overlay_place(PERF_CORNER_TOP_RIGHT, w, h, 1920, 1080, &panel, 1, &x, &y) && x == 1280 - PERF_GAP - w && y == PERF_MARGIN_Y);
        CHECK(perf_overlay_place(PERF_CORNER_BOTTOM_RIGHT, w, h, 1920, 1080, &panel, 1, &x, &y) && x == 1280 - PERF_GAP - w && y == 1080 - PERF_MARGIN_Y - h);
        CHECK(perf_overlay_place(PERF_CORNER_TOP_LEFT, w, h, 1920, 1080, &panel, 1, &x, &y) && x == 48);
    }
    // the system-card notice (960 x 112, top centre) and a toast together
    perf_overlay_size(PERF_LEVEL_GRAPH, &w, &h);
    struct perf_rect two[2] = { { 480, 24, 960, 112 }, { 1920 - 48 - 440, 48, 440, 116 } };
    CHECK(perf_overlay_place(PERF_CORNER_TOP_RIGHT, w, h, 1920, 1080, two, 2, &x, &y) && y == 48 + 116 + PERF_GAP);
    for (int i = 0; i < 2; i++) CHECK(!touches(x, y, w, h, &two[i]));
    // nowhere to go inside the safe area: hidden, never pushed off screen
    struct perf_rect wall = { 0, 100, 1920, 700 };
    perf_overlay_size(PERF_LEVEL_FULL, &w, &h);
    CHECK(!perf_overlay_place(PERF_CORNER_TOP_LEFT, w, h, 1920, 1080, &wall, 1, &x, &y));
    CHECK(!perf_overlay_place(PERF_CORNER_TOP_LEFT, w, h, w + 95, 1080, 0, 0, &x, &y));
    CHECK(perf_overlay_place(PERF_CORNER_TOP_LEFT, w, h, w + 96, h + 54, 0, 0, &x, &y));
}

int main(int argc, char **argv);
static void test_overlay(void)
{
    // -- a new console, developer mode off: nothing at all happens
    CHECK(os_settings_perf_level() == PERF_LEVEL_OFF && !os_settings_stored());
    clock_reads = 0;
    for (int i = 0; i < 1000; i++) { perf_overlay_prepare(); perf_overlay_frame_latched(1000 + (uint64_t)i); perf_overlay_sample(); }
    CHECK(!sets && !hides && !argbs && !cleans && !clock_reads && !stats_calls && !rect_calls && !hidden_calls && !source_calls());
    CHECK(frames.count == 0 && frames.last == 0);

    // -- still no developer mode: the user picks FPS in the mini-dash
    CHECK(os_settings_set_perf_level(PERF_LEVEL_FPS) == 0 && os_settings_stored());
    n_texts = 0;
    perf_overlay_prepare();
    CHECK(sets == 1 && cleans == 1 && argbs == 1 && stats_calls == 1 && said("59.9 FPS"));
    CHECK(plane.w == 136 && plane.h == 38 && plane.pitch == 544 && clean_bytes == 136 * 38 * 4);
    CHECK(plane.x == 1920 - 48 - 136 && plane.y == PERF_MARGIN_Y && inside_safe_area());
    // The dashboard draws its own clock and status icons from 5 % down (y = 54 at 1080p):
    // the compact levels must end above that row, as the developer badge did.
    CHECK(plane.y + (int)plane.h <= 54);
    { uint32_t cl, last, mx, n; perf_overlay_cost(&cl, &last, &mx, &n); CHECK(cl == PERF_LEVEL_FPS && n >= 1 && mx >= last); }
    CHECK(plane.px[0] == 0);                                         // outside the rounded corner: transparent
    CHECK(plane.px[plane.w * 19 + 4] == (0xc0000000u | C_BG));       // the plate: 75 %
    CHECK(count_colour(C_TEXT) > 20);                                // real glyphs were drawn, opaque
    for (unsigned j = 0; j < plane.h; j++)
        for (unsigned i = 0; i < plane.w; i++) {
            uint32_t v = plane.px[j * plane.w + i], a = v >> 24;
            int corner = (i < 8 || i >= plane.w - 8) && (j < 8 || j >= plane.h - 8);
            if (corner ? (a > 0xc0 || (a && (v & 0xffffff) != C_BG)) : (a != 0xc0 && a != 0xff)) { CHECK(!"plate 75 %, content opaque, corners fade out"); j = plane.h; break; }
        }
    CHECK(plane.px[plane.w - 1] == 0 && plane.px[plane.w * (plane.h - 1)] == 0 && plane.px[8 * plane.w + 8] == (0xc0000000u | C_BG));
    // at most two repaints a second, alternating buffers, the measured value
    const uint32_t *first = plane.px;
    sample_fps = 141; tick(499999); perf_overlay_prepare();
    CHECK(sets == 1 && cleans == 1 && stats_calls == 1);
    n_texts = 0; tick(2); perf_overlay_prepare();
    CHECK(sets == 2 && cleans == 2 && plane.px != first && previous == first && said("14.1 FPS"));
    sample_fps = 0; show();
    CHECK(sets == 3 && plane.px == first && said("0.0 FPS"));
    // level 1 keeps no ring and never touches the slow sources
    for (int i = 0; i < 200; i++) perf_overlay_frame_latched(clock_value + (uint64_t)i * 16667);
    for (int i = 0; i < 50; i++) { tick(250000); perf_overlay_sample(); }
    CHECK(frames.count == 0 && !source_calls());
    sample_fps = 599;

    // -- off again: the plane goes once, then nothing
    unsigned s0 = sets, c0 = cleans;
    CHECK(os_settings_set_perf_level(PERF_LEVEL_OFF) == 0);
    perf_overlay_prepare();
    CHECK(hides == 1 && !plane.px);
    clock_reads = 0; rect_calls = 0; hidden_calls = 0;
    for (int i = 0; i < 100; i++) { tick(600000); perf_overlay_prepare(); perf_overlay_frame_latched(clock_value); perf_overlay_sample(); }
    CHECK(hides == 1 && sets == s0 && cleans == c0 && !clock_reads && !rect_calls && !hidden_calls && !source_calls());

    // -- every level in every corner, on screen and inside the safe area
    realistic();
    for (int level = 1; level < PERF_LEVELS; level++)
        for (int corner = 0; corner < PERF_CORNERS; corner++) {
            int w, h;
            perf_overlay_size(level, &w, &h);
            os_settings_set_perf_level(level);
            os_settings_set_perf_corner(corner);
            unsigned before = sets;
            perf_overlay_prepare();                                   // a settings change repaints at once
            CHECK(sets == before + 1 && plane.px && (int)plane.w == w && (int)plane.h == h && plane.pitch == (unsigned)w * 4);
            CHECK(clean_bytes == (unsigned long)w * (unsigned long)h * 4 && inside_safe_area());
            CHECK(plane.x == (corner == PERF_CORNER_TOP_RIGHT || corner == PERF_CORNER_BOTTOM_RIGHT ? 1920 - 48 - w : 48));
            CHECK(plane.y == (corner >= PERF_CORNER_BOTTOM_LEFT ? 1080 - PERF_MARGIN_Y - h : PERF_MARGIN_Y));
            CHECK(plane.px[0] == 0 && plane.px[plane.w * plane.h - 1] == 0 && count_colour(C_TEXT) > 20);
            CHECK(plane.px[plane.w * 3 + plane.w / 2] == (0xc0000000u | C_BG));
        }

    // -- level 2: the ring fills from latched frames and is drawn
    os_settings_set_perf_level(PERF_LEVEL_GRAPH);
    os_settings_set_perf_corner(PERF_CORNER_TOP_RIGHT);
    n_texts = 0; perf_overlay_prepare();
    CHECK(said("-- ms") && !count_colour(C_GOOD) && frames.count == 0);        // nothing measured yet: no bars, no number
    feed_frames(40);
    CHECK(frames.count == 39);                                                // the first latch only starts the clock
    show();
    CHECK(count_colour(C_GOOD) > 0 && count_colour(C_WARN) > 0 && count_colour(C_BAD) > 0 && count_colour(C_RULE) > 0);
    CHECK(said("59.9 FPS") && !said("-- ms"));
    feed_frames(500);
    CHECK(frames.count == PERF_RING);
    unsigned c1 = cleans;
    for (int i = 0; i < 30; i++) { tick(16667); perf_overlay_frame_latched(clock_value); perf_overlay_prepare(); }   // half a second of frames
    CHECK(cleans - c1 <= 2);                                                  // still bounded by time, not by frames
    CHECK(!source_calls());                                                   // level 2 needs no slow source

    // -- level 3: one slow source per quarter second, and only real numbers
    os_settings_set_perf_level(PERF_LEVEL_DETAIL);
    n_texts = 0; perf_overlay_prepare();
    CHECK(said("main --  system --") && said("--") && !said("OK"));          // no sample yet: dashes, never a made-up value
    unsigned before = source_calls();
    tick(1); perf_overlay_sample();
    CHECK(source_calls() == before + 1 && counter_calls == 1);
    for (int i = 0; i < 100; i++) perf_overlay_sample();                       // every chore pass: nothing until due
    CHECK(source_calls() == before + 1);
    tick(249999); perf_overlay_sample(); CHECK(source_calls() == before + 1);
    tick(2); perf_overlay_sample(); CHECK(temp_calls == 1 && source_calls() == before + 2);
    tick(250001); perf_overlay_sample(); CHECK(throttle_calls == 1 && source_calls() == before + 3);
    tick(250001); perf_overlay_sample(); CHECK(source_calls() == before + 3);  // clocks are for level 4
    CHECK(!clock_calls[0] && !clock_calls[1]);
    unsigned fw = firmware_calls(), cn = counter_calls;
    uint64_t began = clock_value;
    settle_sample();
    CHECK(firmware_calls() - fw <= (clock_value - began) / 500000 + 1);       // at most two firmware calls a second
    CHECK(counter_calls - cn <= (clock_value - began) / 1000000 + 1);         // counters once a second
    struct perf_sample p;
    perf_overlay_sample_read(&p);
    CHECK(p.have && p.gpu_up && p.gpu_busy_x10 == 830 && p.gpu_bin_x10 == 100 && p.gpu_render_x10 == 600 && p.gpu_compute_x10 == 100);
    CHECK(p.gpu_jobs_s == 320 && p.main_pct == 71 && p.sys_pct == 12 && p.worker_pct[0] == 85 && p.worker_pct[1] == 80);
    CHECK(p.temp_mc == 54120 && p.have_throttled && !p.throttled && p.pool_used_kb == 182 * 1024 && p.pool_size_kb == 454 * 1024);
    CHECK(!p.arm_mhz && !p.v3d_mhz);
    show();
    CHECK(said("main 71%  system 12%") && said("83.0% busy") && said("54.1 C") && said("182 / 454 MB") && said("GPU (observed)"));
    // sources that have no answer show as dashes
    fake_counters.gpu_up = 0; fake_counters.workers = 0; fake_counters.sys_busy_pct = -1; fake_counters.pool_size = 0; fake_temp = 0;
    settle_sample(); show();
    CHECK(said("main 71%  system --") && said("Off") && !said("54.1 C") && !said("182 / 454 MB"));
    realistic(); fake_temp = 54120;

    // -- level 4: clocks, per-core rows, power state
    os_settings_set_perf_level(PERF_LEVEL_FULL);
    settle_sample(); settle_sample();
    CHECK(clock_calls[0] >= 1 && clock_calls[1] >= 1);
    show();
    CHECK(said("Core 0 chores") && said("12%") && said("Core 1 game") && said("71%") && said("Core 2 workers") && said("85%") &&
          said("Core 3 workers") && said("80%"));
    // the dashboard up: the foreground runs on core 3, core 1 sleeps
    fake_counters.fg_core = 3; settle_sample(); settle_sample(); show();
    CHECK(said("Core 1 (no game)") && said("0%") && said("Core 3 system") && said("51%") && !said("Core 1 game"));
    // no per-core figures (single-core build): the older rows, by what they measure
    fake_counters.cores = 0; settle_sample(); show();
    CHECK(said("Foreground") && said("Worker 1") && said("Worker 2") && !said("Core 3 system"));
    realistic(); settle_sample(); settle_sample();
    CHECK(said("10 / 60 / 10 %") && said("320 /s") && said("ARM 1800  V3D 500 MHz") && said("OK") && said("Bin / render / compute"));
    static const struct { uint32_t bits; const char *text; } power[] = {
        { 0x1, "Under-voltage" }, { 0x50005, "Under-voltage" }, { 0x4, "Throttled" }, { 0x2, "Frequency capped" }, { 0x8, "Frequency capped" },
        { 0x10000, "Under-voltage earlier" }, { 0x40000, "Throttled earlier" }, { 0x20000, "Throttled earlier" }, { 0, "OK" } };
    for (unsigned i = 0; i < sizeof power / sizeof power[0]; i++) {
        fake_throttled = power[i].bits;
        settle_sample(); show();
        CHECK(said(power[i].text));
    }
    fake_counters.workers = 0; fake_counters.cores = 0; settle_sample(); show();
    CHECK(said("--"));                                                        // no worker cores: dashes on their rows
    realistic();
    // dropping below level 3 stops the sources and forgets the old numbers
    os_settings_set_perf_level(PERF_LEVEL_GRAPH);
    perf_overlay_sample();
    before = source_calls();
    for (int i = 0; i < 20; i++) { tick(250001); perf_overlay_sample(); }
    perf_overlay_sample_read(&p);
    CHECK(source_calls() == before && !p.have && !p.temp_mc && !p.arm_mhz && !p.have_throttled);

    // -- other OS planes: stepped past without a repaint; back when they go
    os_settings_set_perf_level(PERF_LEVEL_FPS);
    perf_overlay_prepare();
    CHECK(plane.x == 1736 && plane.y == PERF_MARGIN_Y);
    unsigned c2 = cleans, s2 = sets;
    obstacle[4] = (struct perf_rect){ 1920 - 48 - 440, 48, 440, 116 }; obstacle_on[4] = 1;    // a toast, same corner
    tick(1000); perf_overlay_prepare();
    CHECK(cleans == c2 && sets == s2 + 1 && plane.x == 1736 && plane.y == 48 + 116 + PERF_GAP && inside_safe_area());
    obstacle_on[4] = 0; tick(1000); perf_overlay_prepare();
    CHECK(cleans == c2 && plane.y == PERF_MARGIN_Y);
    obstacle[3] = (struct perf_rect){ 1280, 0, 640, 1080 }; obstacle_on[3] = 1;               // the mini-dash opens
    tick(1000); perf_overlay_prepare();
    CHECK(cleans == c2 && plane.x == 1280 - PERF_GAP - 136 && plane.y == PERF_MARGIN_Y);
    obstacle_on[5] = 1; obstacle[5] = (struct perf_rect){ 0, 0, 1920, 1080 };                 // the pointer is never an obstacle
    tick(1000); perf_overlay_prepare();
    CHECK(plane.px && plane.x == 1280 - PERF_GAP - 136);
    obstacle_on[5] = 0;
    // Found on hardware: the mini-dash pauses the program underneath, and the
    // gap across the pause was drawn as one enormous frame (and as the maximum).
    os_settings_set_perf_level(PERF_LEVEL_DETAIL);
    obstacle_on[3] = 0; tick(1000); perf_overlay_prepare();
    for (int i = 0; i < 40; i++) { tick(16667); perf_overlay_frame_latched(clock_value); }
    obstacle_on[3] = 1; tick(700000); perf_overlay_prepare();        // open for 0.7 s
    obstacle_on[3] = 0; tick(1000); perf_overlay_prepare();
    for (int i = 0; i < 40; i++) { tick(16667); perf_overlay_frame_latched(clock_value); }
    n_texts = 0; tick(600000); perf_overlay_prepare();
    CHECK(said("max 16.7 ms") && said("min 16.7"));
    os_settings_set_perf_level(PERF_LEVEL_FPS); tick(1000); perf_overlay_prepare();
    obstacle[6] = (struct perf_rect){ 0, 0, 1920, 1000 }; obstacle_on[6] = 1;                 // no room: hidden, not shoved off screen
    unsigned h2 = hides;
    tick(1000); perf_overlay_prepare();
    CHECK(hides == h2 + 1 && !plane.px);
    tick(1000); perf_overlay_prepare(); CHECK(hides == h2 + 1);
    obstacle_on[6] = 0; tick(1000); perf_overlay_prepare();
    CHECK(plane.px && plane.x == 1736 && plane.y == PERF_MARGIN_Y);
    // launch artwork owns the screen: hidden, and back at the first game frame
    fake_hidden = 1; h2 = hides; tick(1000); perf_overlay_prepare();
    CHECK(hides == h2 + 1 && !plane.px);
    fake_hidden = 0; tick(1000); perf_overlay_prepare();
    CHECK(plane.px && plane.y == PERF_MARGIN_Y);

    // -- a screen too small for the level gets the largest one that fits
    os_settings_set_perf_level(PERF_LEVEL_FULL);
    scr_w = 800; scr_h = 400; perf_overlay_prepare();
    CHECK(plane.px && plane.w == 340 && plane.h == PANEL_H(DETAIL_ROWS) && inside_safe_area());
    scr_w = 500; scr_h = 100; perf_overlay_prepare();
    CHECK(plane.px && plane.w == 136 && inside_safe_area());
    scr_w = 200; scr_h = 80; h2 = hides; perf_overlay_prepare();
    CHECK(!plane.px && hides == h2 + 1);
    scr_w = 1920; scr_h = 1080; perf_overlay_prepare();
    CHECK(plane.px && plane.h == PANEL_H(FULL_ROWS + 2));
}

// Developer mode (src/net/devmode.c, remote.c) and the overlay are separate
// switches. remote.c only tells os_settings what developer mode is; nothing
// flows the other way. Modelled here with the real devmode rules.
// PDR1: the scale shows in every level while reports keep coming, and goes after 3 s or a 0.
static void test_dynres(void)
{
    realistic();
    os_settings_set_perf_corner(PERF_CORNER_TOP_RIGHT);
    for (int level = 1; level < PERF_LEVELS; level++) {
        os_settings_set_perf_level(level);
        perf_overlay_dynres(0, 0, 0, 0);
        show();
        int w0 = (int)plane.w, h0 = (int)plane.h;
        if (level == PERF_LEVEL_FULL)      // full: always the resolution and dynamic resolution's state
            CHECK(said("Resolution") && said("1280x720 -> 1920x1080") && said("Dynamic") && said("off") && !said("1440x810 (75%)"));
        else CHECK(!said("Resolution") && !said("1440x810 (75%)"));
        perf_overlay_dynres(750, 1440, 810, 350);
        show();
        if (level == PERF_LEVEL_FULL) {
            CHECK(said("1440x810 -> 1920x1080") && said("75%, min 35%") && (int)plane.h == h0);
            perf_overlay_dynres2(750, 1440, 810, 350, 812, 0);           // GPU-driven: its share of the budget
            show();
            CHECK(said("75%, min 35%, GPU 81%"));
            perf_overlay_dynres2(750, 1440, 810, 350, 240, PIN_DYNRES_F_CPU_BOUND);
            show();
            CHECK(said("75%, min 35%, CPU-bound") && !said("75%, min 35%, GPU 24%"));
            perf_overlay_dynres(750, 1440, 810, 350);
        }
        else if (level >= PERF_LEVEL_DETAIL) CHECK(said("Resolution") && said("1440x810 (75%)") && (int)plane.h == h0 + 26);
        else if (level == PERF_LEVEL_FPS) CHECK(said("59.9 FPS  75%") && (int)plane.h == h0);
        else CHECK(said("75% res") && (int)plane.h == h0);
        CHECK((int)plane.w == w0 && inside_safe_area());
        tick(3100000);                                       // no report for over 3 s: gone
        show();
        CHECK(!said("75% res") && !said("1440x810 (75%)") && (int)plane.h == h0);
        if (level != PERF_LEVEL_FULL) CHECK(!said("Resolution"));
    }
    perf_overlay_dynres(1000, 1920, 1080, 500);
    int dw = 0, dh = 0;
    uint32_t sc, ww, hh;
    uint32_t mn;
    CHECK(perf_overlay_dynres_get(&sc, &ww, &hh, &mn) && sc == 1000 && ww == 1920 && hh == 1080 && mn == 500);
    perf_overlay_dynres(0, 0, 0, 0);
    CHECK(!perf_overlay_dynres_get(&sc, &ww, &hh, &mn));
    perf_overlay_size_dyn(PERF_LEVEL_FULL, 1, &dw, &dh);
    CHECK(dw * dh == PERF_MAX_PIXELS);
}

static void test_devmode(void)
{
    struct { int choice, keyfile, enabled, listening; } remote = { 0, 0, 0, 0 }, was;
    // developer mode off: every overlay level works
    remote.enabled = devmode_effective(remote.choice, remote.keyfile, 0);
    os_settings_devmode_hint(remote.enabled);
    was = remote;
    for (int level = PERF_LEVELS - 1; level >= 0; level--) {
        os_settings_set_perf_level(level);
        perf_overlay_prepare();
        CHECK((plane.px != 0) == (level != PERF_LEVEL_OFF));
        CHECK(os_settings_perf_level() == level);
    }
    CHECK(!memcmp(&remote, &was, sizeof remote) && !remote.enabled && !remote.listening);
    // turning developer mode on or off does not move a stored overlay choice
    os_settings_set_perf_level(PERF_LEVEL_GRAPH);
    remote.choice = 1; remote.enabled = devmode_effective(1, 0, 0); remote.listening = 1;
    os_settings_devmode_hint(remote.enabled);
    CHECK(os_settings_perf_level() == PERF_LEVEL_GRAPH);
    os_settings_set_perf_level(PERF_LEVEL_OFF);
    CHECK(os_settings_perf_level() == PERF_LEVEL_OFF && remote.enabled && remote.listening);      // overlay off, developer mode still on
    os_settings_devmode_hint(0);
    CHECK(os_settings_perf_level() == PERF_LEVEL_OFF);
    char js[1024];
    struct os_settings s;
    os_settings_get(&s);
    CHECK(os_settings_format(&s, js, sizeof js) > 0 && !strstr(js, "dev") && !strstr(js, "remote") && !strstr(js, "enabled"));
}

// Runs in its own process (settings start empty): `settings` argument.
static int test_store(void)
{
    // the key is not mounted yet: no I/O at all
    mounted = 0;
    for (int i = 0; i < 10; i++) { tick(1500000); os_settings_poll(); }
    CHECK(!reads && !writes);
    // developer mode on, nothing stored: the old badge's behaviour is the default, and it is not written
    os_settings_devmode_hint(1);
    CHECK(os_settings_perf_level() == PERF_LEVEL_FPS && os_settings_perf_corner() == PERF_CORNER_TOP_RIGHT && !os_settings_stored());
    perf_overlay_prepare();
    CHECK(plane.px && plane.w == 136 && plane.x == 1736 && plane.y == PERF_MARGIN_Y);
    mounted = 1; tick(1500000); os_settings_poll();
    CHECK(reads == 1 && !writes && !os_settings_stored() && !file_present);   // no file: defaults, nothing written
    os_settings_devmode_hint(0);
    CHECK(os_settings_perf_level() == PERF_LEVEL_OFF);                        // developer mode off again: so is the default badge
    perf_overlay_prepare();
    CHECK(!plane.px);
    for (int i = 0; i < 5; i++) { tick(1500000); os_settings_poll(); }
    CHECK(reads == 1 && !writes);
    // a choice is saved once, by the next poll at least a second later
    os_settings_set_perf_level(PERF_LEVEL_DETAIL);
    os_settings_set_perf_corner(PERF_CORNER_BOTTOM_LEFT);
    os_settings_poll();
    CHECK(!writes);                                                           // inside the same second: deferred
    tick(1000000); os_settings_poll();
    CHECK(writes == 1 && file_present);
    CHECK(strstr(file_text, "\"level\": \"detail\"") && strstr(file_text, "\"corner\": \"bottom-left\"") && strstr(file_text, "\"version\": 1"));
    for (int i = 0; i < 5; i++) { tick(1500000); os_settings_poll(); }
    CHECK(writes == 1 && reads == 1);
    // a failed write is retried, not forgotten
    write_fails = 1; os_settings_set_perf_level(PERF_LEVEL_FULL);
    tick(1500000); os_settings_poll(); CHECK(writes == 2 && strstr(file_text, "detail"));
    write_fails = 0; tick(1500000); os_settings_poll(); CHECK(writes == 3 && strstr(file_text, "\"full\""));
    // developer mode cannot change a stored choice
    os_settings_devmode_hint(1); CHECK(os_settings_perf_level() == PERF_LEVEL_FULL);
    os_settings_devmode_hint(0); CHECK(os_settings_perf_level() == PERF_LEVEL_FULL);
    return fails;
}

// Second process: what the first one wrote is what a reboot loads.
static int test_load(const char *path, int want_level, int want_corner, int want_stored)
{
    FILE *f = fopen(path, "rb");                   // bytes as they are, NULs included
    assert(f);
    size_t got = fread(file_text, 1, sizeof file_text - 1, f);
    fclose(f);
    file_text[got] = 0;
    file_present = 1;
    os_settings_devmode_hint(0);
    tick(1500000); os_settings_poll();
    CHECK(reads == 1 && os_settings_stored() == want_stored);
    CHECK(os_settings_perf_level() == want_level && os_settings_perf_corner() == want_corner);
    for (int i = 0; i < 5; i++) { tick(1500000); os_settings_poll(); }
    CHECK(reads == 1 && !writes);                                             // loading never rewrites the file
    perf_overlay_prepare();
    CHECK((plane.px != 0) == (want_level != PERF_LEVEL_OFF));
    if (!want_stored) {                                                       // a corrupt file: the next choice replaces it
        os_settings_devmode_hint(1);
        CHECK(os_settings_perf_level() == PERF_LEVEL_FPS);                    // defaults, as with no file
        os_settings_set_perf_corner(PERF_CORNER_BOTTOM_RIGHT);
        tick(1500000); os_settings_poll();
        struct os_settings s; os_settings_defaults(&s, 0);
        CHECK(writes == 1 && os_settings_parse(file_text, strlen(file_text), &s) == 0);
        CHECK(s.perf_level == PERF_LEVEL_FPS && s.perf_corner == PERF_CORNER_BOTTOM_RIGHT);
    }
    return fails;
}

// A choice made before the system key mounts wins over the file and is written.
static int test_early_choice(void)
{
    snprintf(file_text, sizeof file_text, "{\"performance_overlay\":{\"level\":\"full\",\"corner\":\"top-left\"}}");
    file_present = 1; mounted = 0;
    os_settings_set_perf_level(PERF_LEVEL_GRAPH);
    tick(1500000); os_settings_poll();
    CHECK(!reads && !writes);
    mounted = 1; tick(1500000); os_settings_poll();
    CHECK(reads == 1 && writes == 1 && os_settings_perf_level() == PERF_LEVEL_GRAPH && os_settings_perf_corner() == PERF_CORNER_TOP_RIGHT);
    CHECK(strstr(file_text, "\"graph\"") && strstr(file_text, "\"top-right\""));
    return fails;
}

// ---- previews ----------------------------------------------------------------------------
static unsigned char frame[1920 * 1080 * 3];
static void write_preview(const char *dir, const char *name)
{
    for (int j = 0; j < 1080; j++)                         // a stand-in game picture: sky, hills, a bright sun
        for (int i = 0; i < 1920; i++) {
            unsigned char *o = frame + (j * 1920 + i) * 3;
            int hill = 620 + (int)(60 * (((i * 7) % 640) < 320 ? ((i * 7) % 640) : 640 - ((i * 7) % 640)) / 320);
            long dx = i - 1500, dy = j - 240, d2 = dx * dx + dy * dy;
            if (d2 < 90 * 90) { o[0] = 255; o[1] = 236; o[2] = 170; }
            else if (j > hill) { o[0] = (unsigned char)(34 + (j - hill) / 8); o[1] = (unsigned char)(110 - (j - hill) / 10); o[2] = 60; }
            else { o[0] = (unsigned char)(70 + j / 6); o[1] = (unsigned char)(130 + j / 9); o[2] = (unsigned char)(215 - j / 12); }
        }
    for (int k = 0; k < 8; k++)                             // stand-ins for the other OS planes (a toast, the mini-dash)
        for (int j = 0; obstacle_on[k] && j < obstacle[k].h; j++)
            for (int i = 0; i < obstacle[k].w; i++) {
                unsigned char *o = frame + ((obstacle[k].y + j) * 1920 + obstacle[k].x + i) * 3;
                int edge = i < 2 || j < 2 || i >= obstacle[k].w - 2 || j >= obstacle[k].h - 2;
                o[0] = (unsigned char)(edge ? 70 : 24); o[1] = (unsigned char)(edge ? 74 : 24); o[2] = (unsigned char)(edge ? 90 : 30);
            }
    for (unsigned j = 0; plane.px && j < plane.h; j++)
        for (unsigned i = 0; i < plane.w; i++) {
            uint32_t c = plane.px[j * plane.w + i], a = c >> 24;
            unsigned char *o = frame + (((unsigned)plane.y + j) * 1920 + (unsigned)plane.x + i) * 3;
            o[0] = (unsigned char)((((c >> 16) & 255) * a + o[0] * (255 - a)) / 255);
            o[1] = (unsigned char)((((c >> 8) & 255) * a + o[1] * (255 - a)) / 255);
            o[2] = (unsigned char)(((c & 255) * a + o[2] * (255 - a)) / 255);
        }
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    assert(f);
    fprintf(f, "P6\n1920 1080\n255\n");
    fwrite(frame, 1, sizeof frame, f);
    fclose(f);
}

static void previews(const char *dir)
{
    realistic();
    sample_fps = 485;                                      // what feed_frames() averages (20.6 ms)
    for (int level = 1; level < PERF_LEVELS; level++)
        for (int corner = 0; corner < PERF_CORNERS; corner++) {
            os_settings_set_perf_level(level);
            os_settings_set_perf_corner(corner);
            perf_overlay_prepare();
            feed_frames(300);
            if (level >= PERF_LEVEL_DETAIL) { settle_sample(); settle_sample(); }
            show();
            char name[64];
            snprintf(name, sizeof name, "level%d-%s-%s", level, os_settings_level_name(level), os_settings_corner_name(corner));
            write_preview(dir, name);
        }
    // a game at a dynamic resolution (PDR1)
    for (int level = 1; level < PERF_LEVELS; level++) {
        os_settings_set_perf_level(level);
        os_settings_set_perf_corner(PERF_CORNER_TOP_RIGHT);
        perf_overlay_dynres(750, 1440, 810, 350);
        show();
        char name[64];
        snprintf(name, sizeof name, "dynres-level%d-%s", level, os_settings_level_name(level));
        write_preview(dir, name);
    }
    perf_overlay_dynres(0, 0, 0, 0);
    // how it steps aside: a toast in the same corner, and the open mini-dash
    os_settings_set_perf_level(PERF_LEVEL_GRAPH);
    os_settings_set_perf_corner(PERF_CORNER_TOP_RIGHT);
    perf_overlay_prepare();
    feed_frames(300);
    obstacle[4] = (struct perf_rect){ 1920 - 48 - 440, 48, 440, 116 }; obstacle_on[4] = 1;
    show(); write_preview(dir, "avoid-toast-level2-top-right");
    obstacle_on[4] = 0;
    obstacle[3] = (struct perf_rect){ 1280, 0, 640, 1080 }; obstacle_on[3] = 1;
    show(); write_preview(dir, "avoid-minidash-level2-top-right");
}

static void bench(void)
{
    realistic();
    os_settings_set_perf_level(PERF_LEVEL_FULL);
    perf_overlay_prepare();
    feed_frames(300); settle_sample(); settle_sample();
    sysui_fonts_init();
    for (int level = 1; level < PERF_LEVELS; level++) {
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        for (int i = 0; i < 2000; i++) paint(level, 599);
        clock_gettime(CLOCK_MONOTONIC, &b);
        double us = ((double)(b.tv_sec - a.tv_sec) * 1e9 + (double)(b.tv_nsec - a.tv_nsec)) / 2000 / 1000;
        int w, h;
        perf_overlay_size(level, &w, &h);
        printf("bench level %d: %dx%d, %d bytes, %.1f us per paint on this host\n", level, w, h, w * h * 4, us);
    }
}

// USE_SMP < 2: no chore core, so perf_overlay_prepare() steps the sampler.
static int test_single_core(void)
{
    realistic();
    os_settings_set_perf_level(PERF_LEVEL_DETAIL);
    uint64_t began = clock_value;
    for (int i = 0; i < 600; i++) {                        // ten seconds of 60 fps builds
        tick(16667);
        fake_counters.gpu_us[1] += 10000; fake_counters.vblank_wait_us += 5000;
        perf_overlay_prepare();
    }
    struct perf_sample p;
    perf_overlay_sample_read(&p);
    CHECK(p.have && p.temp_mc == 54120 && p.have_throttled && p.gpu_busy_x10 > 590 && p.gpu_busy_x10 < 610 && p.main_pct == 70);
    CHECK(source_calls() <= (clock_value - began) / 250000 + 1 && firmware_calls() <= (clock_value - began) / 500000 + 1);
    os_settings_set_perf_level(PERF_LEVEL_FPS);
    unsigned before = source_calls();
    for (int i = 0; i < 600; i++) { tick(16667); perf_overlay_prepare(); }
    CHECK(source_calls() == before);
    if (!fails) printf("single core: %d checks\n", checks);
    return fails;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "single")) return test_single_core() ? 1 : 0;
    if (argc == 3 && !strcmp(argv[1], "preview")) { previews(argv[2]); return 0; }
    if (argc == 2 && !strcmp(argv[1], "bench")) { bench(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "store")) return test_store() ? 1 : (printf("store: %d checks\n", checks), 0);
    if (argc == 2 && !strcmp(argv[1], "early")) return test_early_choice() ? 1 : (printf("early choice: %d checks\n", checks), 0);
    if (argc == 6 && !strcmp(argv[1], "load")) {
        int r = test_load(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
        if (!r) printf("load: %d checks\n", checks);
        return r ? 1 : 0;
    }
    test_settings_text();
    test_ring();
    test_place();
    test_overlay();
    test_dynres();
    test_devmode();
    if (fails) { printf("%d of %d checks FAILED\n", fails, checks); return 1; }
    printf("Performance overlay PASS (%d checks): off = no plane and no work, on without developer mode, every level in "
           "every corner inside the safe area, 2 Hz bound, alternating buffers, ring wrap, staged slow sources, "
           "other OS planes, launch artwork, small screens, developer mode untouched\n", checks);
    return 0;
}
