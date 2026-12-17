// perf_overlay.c - the OS performance overlay (perf_overlay.h,
// docs/performance-overlay.md). One small ARGB plane on HVS overlay slot 7,
// composed by the HVS over whatever is on screen. Painted by the CPU at most
// twice a second inside display-list builds that happen anyway: no flip, no
// GPU job, no allocation. GPL-2.0-or-later.
#include "perf_overlay.h"
#include "hvs.h"
#include "sysui_draw.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef HOST                                   // host tests supply a clock they can step
uint64_t read_cntpct(void);
uint32_t read_cntfrq(void);
#else
#include "kernel.h"
#endif
void dcache_clean_range(const void *, unsigned long);

// The overlay sits over arbitrary game pictures, so its colours are fixed
// (not the dashboard theme): a dark plate at 75 % with white text.
#define C_BG    0x141824u
#define C_TEXT  0xffffffu
#define C_DIM   0xa3aec2u
#define C_WELL  0x0a0d14u
#define C_RULE  0x39425au
#define C_GOOD  0x4ade80u
#define C_WARN  0xfbbf24u
#define C_BAD   0xf87171u
#define C_ARM   0x60a5fau          // clock graph lines
#define C_V3D   0xc084fcu
#define C_TEMP  0xfb923cu
#define A_PLATE 0xc0000000u

#define FRAME_US      16667u       // the console's 60 Hz display frame
#define GRAPH_MIN_US  33334u       // graph full scale: two frames, more when a frame was longer
#define GRAPH_MAX_US  100000u

// ---- frame-time ring ---------------------------------------------------------
void perf_frames_push(struct perf_frames *f, uint64_t ticks, uint64_t freq)
{
    uint64_t last = f->last;
    f->last = ticks ? ticks : 1;
    if (!last || ticks <= last || !freq) return;
    uint64_t us = (ticks - last) * 1000000u / freq;
    if (us > 1000000u) return;                 // a second without a frame is a pause or a load, not a frame time
    f->us[f->head] = us ? (uint32_t)us : 1u;
    f->head = (f->head + 1) % PERF_RING;
    if (f->count < PERF_RING) f->count++;
}

// The program was paused by the OS: the next latch starts a new interval.
void perf_frames_break(struct perf_frames *f) { f->last = 0; }

uint32_t perf_frames_at(const struct perf_frames *f, unsigned i)
{
    return i < f->count ? f->us[(f->head + PERF_RING - 1 - i) % PERF_RING] : 0;
}

void perf_frames_stats(const struct perf_frames *f, unsigned n, uint32_t *mn, uint32_t *avg, uint32_t *mx)
{
    uint64_t sum = 0;
    uint32_t lo = 0, hi = 0;
    if (n > f->count) n = f->count;
    for (unsigned i = 0; i < n; i++) {
        uint32_t v = perf_frames_at(f, i);
        sum += v;
        if (!i || v < lo) lo = v;
        if (v > hi) hi = v;
    }
    *mn = lo; *mx = hi; *avg = n ? (uint32_t)(sum / n) : 0;
}

// ---- geometry ----------------------------------------------------------------
#define L1_W 136
#define L1_H 38
#define L2_W 580                   // 420 + the clocks text ("62C 1.8/0.5 GHz")
#define L2_H 38
#define PANEL_W 340
#define CLK_TOP 140                // the clocks + temperature graph block (docs/performance.md)
#define CLK_GRAPH_Y 162
#define CLK_GRAPH_H 44
#define PANEL_TOP 214              // first row under the graph blocks
#define ROW_H 26
#define DETAIL_ROWS 4
#define FULL_ROWS 12
#define PANEL_H(rows) (PANEL_TOP + (rows) * ROW_H + 10)
_Static_assert(PANEL_W * PANEL_H(FULL_ROWS + 2) == PERF_MAX_PIXELS, "buffer covers the largest level (with the Resolution and Dynamic rows)");
_Static_assert(L2_W * L2_H <= PERF_MAX_PIXELS && L2_W <= PERF_MAX_W, "buffer covers the strip");

void perf_overlay_size_dyn(int level, int dynres, int *w, int *h)
{
    int extra = dynres ? 1 : 0;
    switch (level) {
    case PERF_LEVEL_FPS:    *w = L1_W; *h = L1_H; break;
    case PERF_LEVEL_GRAPH:  *w = L2_W; *h = L2_H; break;
    case PERF_LEVEL_DETAIL: *w = PANEL_W; *h = PANEL_H(DETAIL_ROWS + extra); break;
    case PERF_LEVEL_FULL:   *w = PANEL_W; *h = PANEL_H(FULL_ROWS + 2); (void)extra; break;   // always Resolution + Dynamic
    default:                *w = *h = 0; break;
    }
}
void perf_overlay_size(int level, int *w, int *h) { perf_overlay_size_dyn(level, 0, w, h); }

// ---- dynamic resolution (PDR1) ---------------------------------------------------
// One writer (the foreground program's report), one reader (the paint): the
// four numbers in one 64-bit word, the time of the report beside it.
static uint64_t dyn_word, dyn_at;
static uint32_t dyn_more;                       // gpu_x10 (low 16 bits), flags (high 16)
void perf_overlay_dynres(uint32_t scale_x10, uint32_t w, uint32_t h, uint32_t min_x10)
{
    perf_overlay_dynres2(scale_x10, w, h, min_x10, 0, 0);
}
void perf_overlay_dynres_more(uint32_t *gpu_x10, uint32_t *flags)
{
    uint32_t m = __atomic_load_n(&dyn_more, __ATOMIC_ACQUIRE);
    *gpu_x10 = m & 0xffff; *flags = m >> 16;
}
void perf_overlay_dynres2(uint32_t scale_x10, uint32_t w, uint32_t h, uint32_t min_x10, uint32_t gpu_x10, uint32_t flags)
{
    __atomic_store_n(&dyn_more, scale_x10 ? (gpu_x10 & 0xffff) | (flags << 16) : 0, __ATOMIC_RELEASE);
    uint64_t v = scale_x10 ? ((uint64_t)(min_x10 & 0xffff) << 48) | ((uint64_t)(scale_x10 & 0xffff) << 32) |
                             ((uint64_t)(w & 0xffff) << 16) | (h & 0xffff) : 0;
    __atomic_store_n(&dyn_at, read_cntpct(), __ATOMIC_RELAXED);
    __atomic_store_n(&dyn_word, v, __ATOMIC_RELEASE);
}
int perf_overlay_dynres_get(uint32_t *scale_x10, uint32_t *w, uint32_t *h, uint32_t *min_x10)
{
    uint64_t v = __atomic_load_n(&dyn_word, __ATOMIC_ACQUIRE), at = __atomic_load_n(&dyn_at, __ATOMIC_RELAXED);
    if (!v || read_cntpct() - at > 3 * (uint64_t)read_cntfrq()) return 0;
    *scale_x10 = (uint32_t)(v >> 32) & 0xffff; *w = (uint32_t)(v >> 16) & 0xffff; *h = (uint32_t)v & 0xffff;
    *min_x10 = (uint32_t)(v >> 48);
    return 1;
}

static int touches(int x, int y, int w, int h, const struct perf_rect *o)
{
    return o->w > 0 && o->h > 0 &&
           x < o->x + o->w + PERF_GAP && o->x < x + w + PERF_GAP &&
           y < o->y + o->h + PERF_GAP && o->y < y + h + PERF_GAP;
}

int perf_overlay_place(int corner, int w, int h, int sw, int sh,
                       const struct perf_rect *ob, int n, int *xo, int *yo)
{
    int right = corner == PERF_CORNER_TOP_RIGHT || corner == PERF_CORNER_BOTTOM_RIGHT;
    int bottom = corner == PERF_CORNER_BOTTOM_LEFT || corner == PERF_CORNER_BOTTOM_RIGHT;
    if (w <= 0 || h <= 0) return 0;
    int x = right ? sw - PERF_MARGIN_X - w : PERF_MARGIN_X;
    int y = bottom ? sh - PERF_MARGIN_Y - h : PERF_MARGIN_Y;
    // Each move is away from the overlay's corner, so this ends: at most one
    // move per obstacle and axis, then a final check.
    for (int pass = 0; pass <= 2 * n; pass++) {
        int moved = 0;
        for (int i = 0; i < n; i++) {
            if (!touches(x, y, w, h, &ob[i])) continue;
            if (ob[i].h * 4 >= sh * 3) x = right ? ob[i].x - PERF_GAP - w : ob[i].x + ob[i].w + PERF_GAP;   // a full-height panel
            else y = bottom ? ob[i].y - PERF_GAP - h : ob[i].y + ob[i].h + PERF_GAP;
            moved = 1;
        }
        if (!moved) break;
    }
    for (int i = 0; i < n; i++) if (touches(x, y, w, h, &ob[i])) return 0;
    if (x < PERF_MARGIN_X || y < PERF_MARGIN_Y || x + w > sw - PERF_MARGIN_X || y + h > sh - PERF_MARGIN_Y) return 0;
    *xo = x; *yo = y;
    return 1;
}

// ---- the slow sample (core 0) ---------------------------------------------------
// One writer (perf_overlay_sample), one reader (the paint): a seqlock.
static struct perf_sample pub;
static uint32_t pub_seq;
static struct {
    int active;
    unsigned step;
    uint64_t due_us;
    struct perf_counters base;
    int have_base;
    struct perf_sample s;
} sm;

static void publish(void)
{
    uint32_t b = pub_seq + 1;
    __atomic_store_n(&pub_seq, b, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    pub = sm.s;
    __atomic_store_n(&pub_seq, b + 1, __ATOMIC_RELEASE);
}

void perf_overlay_sample_read(struct perf_sample *out)
{
    uint32_t s0;
    do {
        while ((s0 = __atomic_load_n(&pub_seq, __ATOMIC_ACQUIRE)) & 1) { }
        *out = pub;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (__atomic_load_n(&pub_seq, __ATOMIC_RELAXED) != s0);
}

static int pct_x10(uint64_t part, uint64_t whole)
{
    if (!whole) return 0;
    uint64_t v = part * 1000u / whole;
    return v > 1000u ? 1000 : (int)v;
}

static void sample_counters(void)
{
    struct perf_counters c;
    memset(&c, 0, sizeof c);
    c.sys_busy_pct = -1;
    perf_src_counters(&c);
    struct perf_sample *s = &sm.s;
    s->gpu_up = c.gpu_up;
    s->pool_used_kb = c.pool_used >> 10;
    s->pool_size_kb = c.pool_size >> 10;
    s->sys_pct = c.sys_busy_pct;
    // The counters only grow. One that went back (its owner restarted) makes
    // this window meaningless: keep the last values and start a new window.
    int sane = sm.have_base && c.now_us > sm.base.now_us && c.gpu_jobs >= sm.base.gpu_jobs &&
               c.vblank_wait_us >= sm.base.vblank_wait_us &&
               c.worker_us[0] >= sm.base.worker_us[0] && c.worker_us[1] >= sm.base.worker_us[1];
    for (int i = 1; i < 4; i++) sane = sane && c.idle_us[i] >= sm.base.idle_us[i];
    for (int i = 0; i < 4; i++) sane = sane && c.gpu_us[i] >= sm.base.gpu_us[i];
    if (sane) {
        uint64_t wall = c.now_us - sm.base.now_us;
        uint64_t d[4], busy = 0;
        for (int i = 0; i < 4; i++) { d[i] = c.gpu_us[i] - sm.base.gpu_us[i]; busy += d[i]; }
        s->gpu_busy_x10 = pct_x10(busy, wall);
        s->gpu_bin_x10 = pct_x10(d[0], wall);
        s->gpu_render_x10 = pct_x10(d[1], wall);
        s->gpu_compute_x10 = pct_x10(d[2], wall);
        s->gpu_jobs_s = (uint32_t)((c.gpu_jobs - sm.base.gpu_jobs) * 1000000u / wall);
        s->main_pct = 100 - (pct_x10(c.vblank_wait_us - sm.base.vblank_wait_us, wall) + 5) / 10;
        for (int i = 0; i < 2; i++)
            s->worker_pct[i] = c.workers ? (pct_x10(c.worker_us[i] - sm.base.worker_us[i], wall) + 5) / 10 : -1;
        // Real per-core load: what each core did not sleep through. The foreground's wait
        // for the display latch is a wait too (it spins there), on whichever core it runs.
        s->fg_core = c.cores && c.fg_core >= 1 && c.fg_core <= 3 && c.fg_core == sm.base.fg_core ? c.fg_core : 0;
        for (int i = 1; i < 4; i++) {
            uint64_t idle = c.idle_us[i] - sm.base.idle_us[i];
            if (i == s->fg_core) idle += c.vblank_wait_us - sm.base.vblank_wait_us;
            s->core_pct[i] = s->fg_core ? 100 - (pct_x10(idle, wall) + 5) / 10 : -1;
        }
        s->have = 1;
    }
    sm.base = c;
    sm.have_base = 1;
}

void perf_overlay_sample(void)
{
    int level = os_settings_perf_level();
    if (level < PERF_LEVEL_DETAIL) {
        if (sm.active) { memset(&sm, 0, sizeof sm); publish(); }   // no stale numbers when it comes back
        return;
    }
    uint64_t now = read_cntpct() / (read_cntfrq() / 1000000u ? read_cntfrq() / 1000000u : 1);
    if (!sm.active) {
        memset(&sm, 0, sizeof sm);
        sm.active = 1;
        sm.s.sys_pct = sm.s.main_pct = sm.s.worker_pct[0] = sm.s.worker_pct[1] = -1;
    } else if (now < sm.due_us) return;
    sm.due_us = now + 250000u;
    // One source per quarter second, so a pass never makes two firmware calls.
    switch (sm.step++ & 3) {
    case 0: sample_counters(); break;
    case 1: sm.s.temp_mc = perf_src_temp_mc(); break;
    case 2: sm.s.throttled = perf_src_throttled(); sm.s.have_throttled = 1; break;
    case 3:
        if (level >= PERF_LEVEL_FULL) {
            if (sm.step & 4) sm.s.arm_mhz = perf_src_clock_hz(0) / 1000000u;
            else sm.s.v3d_mhz = perf_src_clock_hz(1) / 1000000u;
        }
        break;
    }
    publish();
}

// ---- paint -------------------------------------------------------------------
static uint32_t __attribute__((aligned(64))) pixels[2][PERF_MAX_PIXELS];
static struct perf_frames frames;
static int ring_on;                         // the level in force keeps the ring (display path only)
static struct {
    int painted, level, on_screen, x, y, w, h, dyn;
    unsigned buffer, fonts;
    uint32_t gen;
    uint64_t at;
} ov;

void perf_overlay_frame_latched(uint64_t ticks)
{
    if (!ring_on) return;
    perf_frames_push(&frames, ticks, read_cntfrq());
}

static void text_right(struct surf *s, const struct sfont *f, int right, int y, const char *t, uint32_t c)
{
    su_text(s, f, right - su_text_w(f, t), y, t, c, 0);
}

static void fmt_x10(char *o, size_t n, unsigned v, const char *unit) { snprintf(o, n, "%u.%u%s", v / 10, v % 10, unit); }
static void fmt_ms(char *o, size_t n, uint32_t us, const char *unit) { fmt_x10(o, n, (us + 50) / 100, unit); }
static void fmt_pct(char *o, size_t n, int pct) { if (pct < 0) snprintf(o, n, "--"); else snprintf(o, n, "%d%%", pct); }

static uint32_t frame_colour(uint32_t us)
{
    return us <= FRAME_US + FRAME_US / 20 ? C_GOOD : us <= 2 * FRAME_US + FRAME_US / 20 ? C_WARN : C_BAD;
}

// Newest frame at the right, one 2 px bar per latched frame; a rule at 16.7 ms.
static void graph(struct surf *s, int x, int y, int w, int h)
{
    su_fill(s, x, y, w, h, C_WELL);
    unsigned n = (unsigned)w / 2;
    if (n > frames.count) n = frames.count;
    uint32_t mn, avg, mx;
    perf_frames_stats(&frames, n, &mn, &avg, &mx);
    uint32_t scale = GRAPH_MIN_US;
    while (scale < mx && scale < GRAPH_MAX_US) scale += FRAME_US;
    for (unsigned i = 0; i < n; i++) {
        uint32_t us = perf_frames_at(&frames, i);
        int bh = (int)((uint64_t)(us > scale ? scale : us) * (unsigned)h / scale);
        if (bh < 1) bh = 1;
        su_fill(s, x + w - 2 * (int)(i + 1), y + h - bh, 2, bh, frame_colour(us));
    }
    su_fill(s, x, y + h - (int)((uint64_t)FRAME_US * (unsigned)h / scale), w, 1, C_RULE);
}

static void row(struct surf *s, int y, const char *label, const char *value, uint32_t vc)
{
    su_text(s, &sysui_f_small, 14, y, label, C_DIM, 0);
    text_right(s, &sysui_f_small, s->w - 14, y, value, vc);
}

static void core_row(struct surf *s, int y, const char *label, int pct)
{
    char v[16];
    fmt_pct(v, sizeof v, pct);
    row(s, y, label, v, C_TEXT);
    int bx = 168, bw = 96;
    su_fill(s, bx, y + 9, bw, 6, C_WELL);
    if (pct > 0) su_fill(s, bx, y + 9, bw * (pct > 100 ? 100 : pct) / 100, 6, pct >= 90 ? C_WARN : C_GOOD);
}

static void power_text(const struct perf_sample *p, char *o, size_t n, uint32_t *c)
{
    uint32_t t = p->throttled;
    *c = C_BAD;
    if (!p->have_throttled) { snprintf(o, n, "--"); *c = C_TEXT; }
    else if (t & 1) snprintf(o, n, "Under-voltage");
    else if (t & 4) snprintf(o, n, "Throttled");
    else if (t & 0xA) { snprintf(o, n, "Frequency capped"); *c = C_WARN; }
    else if (t & 0x10000) { snprintf(o, n, "Under-voltage earlier"); *c = C_WARN; }
    else if (t & 0xE0000) { snprintf(o, n, "Throttled earlier"); *c = C_WARN; }
    else { snprintf(o, n, "OK"); *c = C_GOOD; }
}

// "62C 1.8/0.5 GHz": the strip's short clocks text.
static void clocks_short(char *o, size_t n, const struct perf_gov_view *g)
{
    char t[12];
    if (g->temp_mc > 0) snprintf(t, sizeof t, "%dC", (g->temp_mc + 500) / 1000); else snprintf(t, sizeof t, "--C");
    snprintf(o, n, "%s %u.%u/%u.%u GHz", t, (g->arm_mhz + 50) / 1000, (g->arm_mhz + 50) % 1000 / 100,
             (g->v3d_mhz + 50) / 1000, (g->v3d_mhz + 50) % 1000 / 100);
}

static int scale_y(int v, int lo, int hi, int y, int h)
{
    if (hi <= lo) return y + h / 2;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return y + h - 1 - (int)((int64_t)(v - lo) * (h - 1) / (hi - lo));
}
// A line through the samples: a 2 px dot per sample, joined vertically to the last.
static void trace(struct surf *s, int x, int w, int y, int h, const struct perf_hist *hs, unsigned n,
                  int which, int lo, int hi, uint32_t c)
{
    int prev = -1;
    for (unsigned i = 0; i < n; i++) {
        const struct perf_hist *e = &hs[n - 1 - i];            // newest at the right
        int px = x + w - 2 * (int)(i + 1);
        if (px < x) break;
        int v = which == 0 ? e->arm : which == 1 ? e->v3d : e->temp_dc;
        if (!v) { prev = -1; continue; }
        int py = scale_y(v, lo, hi, y, h);
        int a = prev < 0 ? py : prev < py ? prev : py, b = prev < 0 ? py : prev > py ? prev : py;
        su_fill(s, px, a, 2, b - a + 2 > h ? h : b - a + 2, c);
        prev = py;
    }
}
// The clocks and temperature, the same 2 px per sample as the frame-time graph
// (two samples a second): ARM and V3D each scaled to the governor's range,
// the temperature 40..90 C with rules at the back-off and the hard limit, and
// a tick on top where the governor stepped down (amber) or the firmware
// throttled (red).
static void clk_graph(struct surf *s, int x, int y, int w, int h, const struct perf_gov_view *g)
{
    static struct perf_hist hs[PERF_HIST];
    su_fill(s, x, y, w, h, C_WELL);
    unsigned n = perf_src_history(hs, (unsigned)w / 2 < PERF_HIST ? (unsigned)w / 2 : PERF_HIST);
    int b = g->back_off_c ? g->back_off_c : 75;
    for (int k = 0; k < 2; k++) {
        int ry = scale_y((b + 5 * k) * 10, 400, 900, y, h);
        for (int i = 0; i < w; i += 6) su_fill(s, x + i, ry, 3, 1, k ? C_BAD : C_RULE);
    }
    int alo = g->arm_lo < g->arm_hi ? g->arm_lo : g->arm_hi - 100, vlo = g->v3d_lo < g->v3d_hi ? g->v3d_lo : g->v3d_hi - 100;
    trace(s, x, w, y + 2, h - 4, hs, n, 2, 400, 900, C_TEMP);
    trace(s, x, w, y + 2, h - 4, hs, n, 1, vlo, g->v3d_hi, C_V3D);
    trace(s, x, w, y + 2, h - 4, hs, n, 0, alo, g->arm_hi, C_ARM);
    for (unsigned i = 0; i < n; i++) {
        uint8_t m = hs[n - 1 - i].marks;
        int px = x + w - 2 * (int)(i + 1);
        if (px < x) break;
        if (m) su_fill(s, px, y, 2, 6, m & PERF_HIST_FW ? C_BAD : C_WARN);
    }
}

static const char *const gov_state_names[] = { "Off", "Max", "Idle", "Recovering", "Warm", "Hot", "Protect" };

static const unsigned char corner_alpha[8][8] = {   // an 8 px radius, 75 % inside (top-left; mirrored for the others)
    {   0,   0,   0,   0,  43, 114, 163, 189 },
    {   0,   0,   0, 114, 192, 192, 192, 192 },
    {   0,   0, 139, 192, 192, 192, 192, 192 },
    {   0, 114, 192, 192, 192, 192, 192, 192 },
    {  43, 192, 192, 192, 192, 192, 192, 192 },
    { 114, 192, 192, 192, 192, 192, 192, 192 },
    { 163, 192, 192, 192, 192, 192, 192, 192 },
    { 189, 192, 192, 192, 192, 192, 192, 192 },
};

static void paint(int level, unsigned fps)
{
    int w, h;
    uint32_t dsc = 0, dw = 0, dh = 0, dmin = 0;
    int dyn = perf_overlay_dynres_get(&dsc, &dw, &dh, &dmin);
    char dyn_t[40] = "";
    if (dyn) snprintf(dyn_t, sizeof dyn_t, "%ux%u (%u%%)", dw, dh, (dsc + 5) / 10);
    perf_overlay_size_dyn(level, dyn, &w, &h);
    ov.buffer ^= 1;
    uint32_t *px = pixels[ov.buffer];
    unsigned long bytes = (unsigned long)w * (unsigned long)h * 4;   // every pixel is written below: no clear
    struct surf s = { px, w, h, w };
    char num[16], t[96], u[64];
    su_fill(&s, 0, 0, w, h, C_BG);
    fmt_x10(num, sizeof num, fps, "");
    uint32_t mn, avg, mx;
    perf_frames_stats(&frames, PERF_RING, &mn, &avg, &mx);
    if (level == PERF_LEVEL_FPS) {
        if (dyn) snprintf(u, sizeof u, "%s FPS  %u%%", num, (dsc + 5) / 10);   // and the resolution scale
        else snprintf(u, sizeof u, "%s FPS", num);
        su_text(&s, &sysui_f_small, (w - su_text_w(&sysui_f_small, u)) / 2, 7, u, C_TEXT, w - 8);
    } else if (level == PERF_LEVEL_GRAPH) {
        snprintf(u, sizeof u, "%s FPS", num);
        su_text(&s, &sysui_f_small, 14, 7, u, C_TEXT, 118);
        if (dyn) snprintf(u, sizeof u, "%u%% res", (dsc + 5) / 10);              // the scale in place of the average
        else if (frames.count) fmt_ms(u, sizeof u, avg, " ms"); else snprintf(u, sizeof u, "-- ms");
        text_right(&s, &sysui_f_small, 206, 7, u, C_DIM);
        graph(&s, 218, 6, 188, 26);
        struct perf_gov_view g;
        perf_src_gov(&g);
        clocks_short(u, sizeof u, &g);
        uint32_t cc = (g.throttled & 0xF) || g.state >= 5 ? C_BAD : g.state == 4 || g.state == 3 ? C_WARN : C_TEXT;
        text_right(&s, &sysui_f_small, w - 14, 7, u, g.have ? cc : C_DIM);
    } else {
        int x = su_text(&s, &sysui_f_title, 14, 9, num, C_TEXT, 0);
        su_text(&s, &sysui_f_small, x + 8, 14, "FPS", C_DIM, 0);
        if (frames.count) fmt_ms(u, sizeof u, avg, " ms avg"); else snprintf(u, sizeof u, "-- ms");
        text_right(&s, &sysui_f_small, w - 14, 14, u, C_TEXT);
        graph(&s, 14, 46, w - 28, 60);
        if (frames.count) {
            fmt_ms(u, sizeof u, mn, "");
            snprintf(t, sizeof t, "min %s", u);
            su_text(&s, &sysui_f_small, 14, 111, t, C_DIM, 0);
            fmt_ms(u, sizeof u, mx, " ms");
            snprintf(t, sizeof t, "max %s", u);
            text_right(&s, &sysui_f_small, w - 14, 111, t, C_DIM);
        } else su_text(&s, &sysui_f_small, 14, 111, "Frame time (latched frames)", C_DIM, 0);
        {
            struct perf_gov_view g;
            perf_src_gov(&g);
            int cx = 14;
            char a[24];
            if (g.arm_mhz) snprintf(a, sizeof a, "ARM %u", g.arm_mhz); else snprintf(a, sizeof a, "ARM --");
            cx = su_text(&s, &sysui_f_small, cx, CLK_TOP, a, C_ARM, 0) + 10;
            if (g.v3d_mhz) snprintf(a, sizeof a, "V3D %u", g.v3d_mhz); else snprintf(a, sizeof a, "V3D --");
            cx = su_text(&s, &sysui_f_small, cx, CLK_TOP, a, C_V3D, 0) + 10;
            if (g.temp_mc > 0) { fmt_x10(a, sizeof a, (unsigned)(g.temp_mc + 50) / 100, " C"); } else snprintf(a, sizeof a, "-- C");
            su_text(&s, &sysui_f_small, cx, CLK_TOP, a, C_TEMP, 0);
            text_right(&s, &sysui_f_small, w - 14, CLK_TOP, g.have && g.state >= 0 && g.state < 7 ? gov_state_names[g.state] : "--",
                       g.state >= 5 ? C_BAD : g.state >= 3 ? C_WARN : C_DIM);
            clk_graph(&s, 14, CLK_GRAPH_Y, w - 28, CLK_GRAPH_H, &g);
        }
        struct perf_sample p;
        perf_overlay_sample_read(&p);
        int y = PANEL_TOP;
        char gpu[80], mem[32], temp[16];
        if (!p.have || !p.gpu_up) snprintf(gpu, sizeof gpu, "%s", p.have ? "Off" : "--");
        else { fmt_x10(u, sizeof u, (unsigned)p.gpu_busy_x10, ""); snprintf(gpu, sizeof gpu, "%s%% busy", u); }
        if (p.pool_size_kb) snprintf(mem, sizeof mem, "%u / %u MB", (p.pool_used_kb + 512) >> 10, (p.pool_size_kb + 512) >> 10);
        else snprintf(mem, sizeof mem, "--");
        if (p.temp_mc) fmt_x10(temp, sizeof temp, (p.temp_mc + 50) / 100, " C"); else snprintf(temp, sizeof temp, "--");
        uint32_t tc = p.temp_mc >= 80000 ? C_BAD : p.temp_mc >= 70000 ? C_WARN : C_TEXT;
        if (level == PERF_LEVEL_DETAIL) {
            char a[16], b[16];
            fmt_pct(a, sizeof a, p.have ? p.main_pct : -1);
            fmt_pct(b, sizeof b, p.have ? p.sys_pct : -1);
            snprintf(t, sizeof t, "main %s  system %s", a, b);
            row(&s, y, "CPU", t, C_TEXT); y += ROW_H;
            row(&s, y, "GPU (observed)", gpu, C_TEXT); y += ROW_H;
            row(&s, y, "Temperature", temp, tc); y += ROW_H;
            row(&s, y, "GPU memory", mem, C_TEXT); y += ROW_H;
            if (dyn) row(&s, y, "Resolution", dyn_t, dsc < 1000 ? C_WARN : C_TEXT);
        } else {
            core_row(&s, y, "Core 0 chores", p.have ? p.sys_pct : -1); y += ROW_H;
            if (p.have && p.fg_core) {
                // each core by what it does now: the foreground thread runs on core 1 for a
                // game and on core 3 for the system side; cores 2 and 3 run app worker threads
                for (int i = 1; i < 4; i++) {
                    char l[24];
                    if (i == p.fg_core) snprintf(l, sizeof l, "Core %d %s", i, i == 1 ? "game" : "system");
                    else if (i == 1) snprintf(l, sizeof l, "Core 1 (no game)");
                    else snprintf(l, sizeof l, "Core %d workers", i);
                    core_row(&s, y, l, p.core_pct[i]); y += ROW_H;
                }
            } else {                               // no per-core figures: the older rows
                core_row(&s, y, "Foreground", p.have ? p.main_pct : -1); y += ROW_H;
                core_row(&s, y, "Worker 1", p.have ? p.worker_pct[0] : -1); y += ROW_H;
                core_row(&s, y, "Worker 2", p.have ? p.worker_pct[1] : -1); y += ROW_H;
            }
            row(&s, y, "GPU (observed)", gpu, C_TEXT); y += ROW_H;
            if (p.have && p.gpu_up)
                snprintf(t, sizeof t, "%d / %d / %d %%", (p.gpu_bin_x10 + 5) / 10, (p.gpu_render_x10 + 5) / 10, (p.gpu_compute_x10 + 5) / 10);
            else snprintf(t, sizeof t, "--");
            row(&s, y, "Bin / render / compute", t, C_TEXT); y += ROW_H;
            if (p.have && p.gpu_up) snprintf(t, sizeof t, "%u /s", p.gpu_jobs_s); else snprintf(t, sizeof t, "--");
            row(&s, y, "GPU jobs", t, C_TEXT); y += ROW_H;
            row(&s, y, "GPU memory", mem, C_TEXT); y += ROW_H;
            row(&s, y, "Temperature", temp, tc); y += ROW_H;
            char a[12], b[12];
            if (p.arm_mhz) snprintf(a, sizeof a, "%u", p.arm_mhz); else snprintf(a, sizeof a, "--");
            if (p.v3d_mhz) snprintf(b, sizeof b, "%u", p.v3d_mhz); else snprintf(b, sizeof b, "--");
            snprintf(t, sizeof t, "ARM %s  V3D %s MHz", a, b);
            row(&s, y, "Clocks", t, C_TEXT); y += ROW_H;
            uint32_t pc;
            power_text(&p, t, sizeof t, &pc);
            row(&s, y, "Power", t, pc); y += ROW_H;
            {
                struct perf_gov_view g;
                perf_src_gov(&g);
                static const char *const mode_names[] = { "off", "protect", "optimal" };
                if (g.have) snprintf(t, sizeof t, "%s %d.%d-%d.%d/%d.%d-%d.%d", g.mode >= 0 && g.mode < 3 ? mode_names[g.mode] : "?",
                                     g.arm_lo / 1000, g.arm_lo % 1000 / 100, g.arm_hi / 1000, g.arm_hi % 1000 / 100,
                                     g.v3d_lo / 1000, g.v3d_lo % 1000 / 100, g.v3d_hi / 1000, g.v3d_hi % 1000 / 100);
                else snprintf(t, sizeof t, "--");
                row(&s, y, "Governor", t, C_TEXT); y += ROW_H;
            }
            // Always: what the program renders -> the display mode; then dynamic resolution's state.
            unsigned rw = 0, rh = 0, ow = 0, oh = 0;
            if (dyn) { rw = dw; rh = dh; } else hvs_main_source(&rw, &rh);
            struct hvs_output ho;
            hvs_output(&ho);
            if (ho.channel >= 0 && ho.out_w) { ow = ho.out_w; oh = ho.out_h; } else hvs_screen_size(&ow, &oh);
            if (rw && ow) snprintf(t, sizeof t, "%ux%u -> %ux%u", rw, rh, ow, oh); else snprintf(t, sizeof t, "--");
            row(&s, y, "Resolution", t, C_TEXT); y += ROW_H;
            // dynamic: the scale, its lowest, and what drives it - the GPU's share of the frame
            // budget, or CPU-bound (frames late while the GPU idles: the size is left alone)
            uint32_t dg = 0, df = 0;
            if (dyn) perf_overlay_dynres_more(&dg, &df);
            int k = 0;
            if (dyn && (dg || df || dmin)) k = snprintf(t, sizeof t, "%u%%", (dsc + 5) / 10);   // the size is on the row above
            else if (dyn) k = snprintf(t, sizeof t, "%s", dyn_t);
            if (dyn && dmin && k < (int)sizeof t) k += snprintf(t + k, sizeof t - k, ", min %u%%", (dmin + 5) / 10);
            if (dyn && (df & 1) && k < (int)sizeof t) k += snprintf(t + k, sizeof t - k, ", CPU-bound");
            else if (dyn && dg && k < (int)sizeof t) k += snprintf(t + k, sizeof t - k, ", GPU %u%%", (dg + 5) / 10);
            if (!dyn) snprintf(t, sizeof t, "off");
            row(&s, y, "Dynamic", t, dyn && dsc < 1000 ? C_WARN : dyn ? C_TEXT : C_DIM);
        }
    }
    // The plate is 75 %, everything drawn on it opaque; then the rounded
    // corners (nothing else is drawn there): straight alpha, so the edge
    // blends with the game picture instead of darkening it.
    for (unsigned long i = 0, n = (unsigned long)w * (unsigned long)h; i < n; i++)
        px[i] |= px[i] == C_BG ? A_PLATE : 0xff000000u;
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++) {
            uint32_t a = corner_alpha[j][i], c = a ? (a << 24) | C_BG : 0;
            px[j * w + i] = px[j * w + (w - 1 - i)] = px[(h - 1 - j) * w + i] = px[(h - 1 - j) * w + (w - 1 - i)] = c;
        }
    dcache_clean_range(px, bytes);
    ov.w = w; ov.h = h;
}

// Measured repaint cost (paint, stats and cache clean), for remote perf.
static uint32_t cost_level, cost_last, cost_max, cost_paints;
void perf_overlay_cost(uint32_t *level, uint32_t *last_us, uint32_t *max_us, uint32_t *paints)
{
    *level = os_settings_perf_level() > PERF_LEVEL_OFF ? __atomic_load_n(&cost_level, __ATOMIC_RELAXED) : 0;
    *last_us = __atomic_load_n(&cost_last, __ATOMIC_RELAXED);
    *max_us = __atomic_load_n(&cost_max, __ATOMIC_RELAXED);
    *paints = __atomic_load_n(&cost_paints, __ATOMIC_RELAXED);
}

static void hide(void)
{
    if (ov.on_screen) hvs_set_overlay(PERF_OV_SLOT, 0, 0, 0, 0, 0, 0);
    ov.on_screen = 0;
}

void perf_overlay_prepare(void)
{
    int level = os_settings_perf_level();
    if (level <= PERF_LEVEL_OFF) {             // off: no plane, no clock read, no paint
        if (ov.on_screen || ov.painted) { hide(); ov.painted = 0; ring_on = 0; frames.count = 0; frames.last = 0; }
        return;
    }
#if !defined(USE_SMP) || USE_SMP < 2
    perf_overlay_sample();                     // no chore core: the display path samples (same 250 ms steps)
#endif
    if (level >= PERF_LEVEL_GRAPH) ring_on = 1;
    else { ring_on = 0; frames.count = 0; frames.last = 0; }
    if (perf_src_hidden()) { hide(); return; }
    unsigned sw = 0, sh = 0;
    hvs_screen_size(&sw, &sh);
    int w = 0, h = 0;
    uint32_t dsc, dw, dh, dmin;
    int dyn = perf_overlay_dynres_get(&dsc, &dw, &dh, &dmin);
    for (; level > PERF_LEVEL_OFF; level--) {  // a small screen gets the largest level that fits
        perf_overlay_size_dyn(level, dyn, &w, &h);
        if ((int)sw >= w + 2 * PERF_MARGIN_X && (int)sh >= h + 2 * PERF_MARGIN_Y) break;
    }
    if (level <= PERF_LEVEL_OFF) { hide(); return; }
    uint64_t now = read_cntpct(), frequency = read_cntfrq();
    uint32_t gen = os_settings_generation();
    int repainted = 0;
    if (!ov.painted || level != ov.level || gen != ov.gen || now - ov.at >= frequency / 2 || dyn != ov.dyn) {
        unsigned fps, max_us;
        hvs_frame_stats(&fps, &max_us);
        (void)max_us;
        if (!ov.fonts) { sysui_fonts_init(); ov.fonts = 1; }
        paint(level, fps);
        ov.painted = 1; ov.level = level; ov.gen = gen; ov.at = now; ov.dyn = dyn;
        // What a repaint costs the frame it lands on (GET /v1/perf "overlay").
        uint32_t us = (uint32_t)((read_cntpct() - now) * 1000000u / frequency);
        if (level != (int)__atomic_load_n(&cost_level, __ATOMIC_RELAXED)) { __atomic_store_n(&cost_max, 0, __ATOMIC_RELAXED); __atomic_store_n(&cost_level, (uint32_t)level, __ATOMIC_RELAXED); }
        __atomic_store_n(&cost_last, us, __ATOMIC_RELAXED);
        if (us > __atomic_load_n(&cost_max, __ATOMIC_RELAXED)) __atomic_store_n(&cost_max, us, __ATOMIC_RELAXED);
        __atomic_store_n(&cost_paints, cost_paints + 1, __ATOMIC_RELAXED);
        repainted = 1;
    }
    // Every build: keep clear of the other OS planes as they come and go.
    struct perf_rect ob[PERF_OV_SLOT];
    int n = 0, x, y;
    for (int i = 0; i < PERF_OV_SLOT; i++) {
        unsigned ow, oh;
        if (i == 5) continue;                  // the pointer passes over everything
        if (i == 3 && hvs_overlay_rect(i, &x, &y, &ow, &oh)) perf_frames_break(&frames);   // the mini-dash pauses what is underneath
        if (hvs_overlay_rect(i, &ob[n].x, &ob[n].y, &ow, &oh)) { ob[n].w = (int)ow; ob[n].h = (int)oh; n++; }
    }
    if (!perf_overlay_place(os_settings_perf_corner(), ov.w, ov.h, (int)sw, (int)sh, ob, n, &x, &y)) { hide(); return; }
    if (repainted || !ov.on_screen || x != ov.x || y != ov.y) {
        hvs_set_overlay_argb(PERF_OV_SLOT, 1);
        hvs_set_overlay(PERF_OV_SLOT, pixels[ov.buffer], (unsigned)ov.w, (unsigned)ov.h, (unsigned)ov.w * 4, x, y);
        ov.on_screen = 1; ov.x = x; ov.y = y;
    }
}
