// clockgov.c - the run-time clock governor (docs/performance.md, clockgov.h).
// Core 0's chore loop calls clockgov_chore() every pass; it works every
// 250 ms: the temperature and get_throttled (two firmware calls), the load
// from the per-core idle and GPU busy counters the performance overlay uses
// (no firmware call), then perf_gov_step() and a set_clock_rate only when a
// clock changes. Every other tick it also reads the two clocks and
// keeps a history sample. GPL-2.0-or-later.
#include "clockgov.h"
#include "dbg.h"
#include "kernel.h"
#include "mb.h"
#include "perf_overlay.h"
#include "v3d.h"
#include <stdio.h>
#include <string.h>

#define TICK_US 250000u

// ---- settings in (perfboot.c on the foreground, read on core 0): a seqlock ----
static struct perf_cfg cfg_pub;
static uint32_t cfg_seq, cfg_set;
void clockgov_set_cfg(const struct perf_cfg *c)
{
    uint32_t b = cfg_seq + 1;
    __atomic_store_n(&cfg_seq, b, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    cfg_pub = *c;
    __atomic_store_n(&cfg_seq, b + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&cfg_set, 1, __ATOMIC_RELEASE);
}
static void cfg_read(struct perf_cfg *o)
{
    uint32_t s0;
    do {
        while ((s0 = __atomic_load_n(&cfg_seq, __ATOMIC_ACQUIRE)) & 1) { }
        *o = cfg_pub;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (__atomic_load_n(&cfg_seq, __ATOMIC_RELAXED) != s0);
}

static uint32_t flags_word;
static int ov_running;
void clockgov_set_flags(uint32_t set, uint32_t clear)
{
    uint32_t f = __atomic_load_n(&flags_word, __ATOMIC_RELAXED), n;
    do n = (f & ~clear) | set; while (!__atomic_compare_exchange_n(&flags_word, &f, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
}
void clockgov_set_ov(int ov) { __atomic_store_n(&ov_running, ov, __ATOMIC_RELAXED); }

// ---- status out (core 0 writes, anyone reads): a seqlock ------------------------
static struct clockgov_status st_pub;
static struct clockgov_hist hist[CLOCKGOV_HIST];
static unsigned hist_head, hist_n;
static uint32_t st_seq;
static void publish_begin(void)
{
    __atomic_store_n(&st_seq, st_seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}
static void publish_end(void) { __atomic_store_n(&st_seq, st_seq + 1, __ATOMIC_RELEASE); }

void clockgov_status(struct clockgov_status *o)
{
    uint32_t s0;
    do {
        while ((s0 = __atomic_load_n(&st_seq, __ATOMIC_ACQUIRE)) & 1) { }
        *o = st_pub;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (__atomic_load_n(&st_seq, __ATOMIC_RELAXED) != s0);
    o->flags = __atomic_load_n(&flags_word, __ATOMIC_RELAXED);
    o->ov = __atomic_load_n(&ov_running, __ATOMIC_RELAXED);
}

unsigned clockgov_history(struct clockgov_hist *out, unsigned max)
{
    uint32_t s0;
    unsigned n;
    do {
        while ((s0 = __atomic_load_n(&st_seq, __ATOMIC_ACQUIRE)) & 1) { }
        n = hist_n < max ? hist_n : max;
        for (unsigned i = 0; i < n; i++) out[i] = hist[(hist_head + CLOCKGOV_HIST - n + i) % CLOCKGOV_HIST];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (__atomic_load_n(&st_seq, __ATOMIC_RELAXED) != s0);
    return n;
}

// ---- the governor ---------------------------------------------------------------
static struct {
    uint64_t due_us;
    unsigned tick;
    struct perf_gov g;
    struct perf_counters base;
    int have_base;
    int fw_arm_min, fw_arm_max, fw_v3d_min, fw_v3d_max;
    int set_arm, set_v3d;          // what we last asked the firmware for (0 = nothing yet)
    uint32_t last_thr;
    int last_mode, last_dbg;
    uint8_t marks;                 // since the last history sample
    int core_pct[4], fg;           // the last tick's per-core busy (cores 1-3), the foreground core
    struct clockgov_status s;
} G;

static uint64_t now_us(void)
{
    uint64_t f = read_cntfrq(), t = read_cntpct();
    return t / f * 1000000u + t % f * 1000000u / f;
}

static int pct(uint64_t part, uint64_t whole) { return whole ? (int)(part * 100u / whole > 100 ? 100 : part * 100u / whole) : 0; }

// The busiest of cores 1-3 (the game core, the system/dashboard side, the
// worker cores) and the V3D, over the last tick. The foreground's wait for
// the display latch counts as idle (it spins there), as in the overlay.
static void load(int *cpu, int *gpu)
{
    struct perf_counters c;
    memset(&c, 0, sizeof c);
    perf_src_counters(&c);
    *cpu = *gpu = -1;
    if (G.have_base && c.now_us > G.base.now_us) {
        uint64_t wall = c.now_us - G.base.now_us;
        if (c.cores) {
            int best = 0, ok = 1;
            for (int i = 1; i < 4; i++) {
                if (c.idle_us[i] < G.base.idle_us[i]) { ok = 0; break; }
                uint64_t idle = c.idle_us[i] - G.base.idle_us[i];
                if (i == c.fg_core && c.vblank_wait_us >= G.base.vblank_wait_us) idle += c.vblank_wait_us - G.base.vblank_wait_us;
                int b = 100 - pct(idle > wall ? wall : idle, wall);
                G.core_pct[i] = b;
                if (b > best) best = b;
            }
            if (ok) *cpu = best;
            G.fg = c.fg_core;
        }
        if (c.gpu_up) {
            uint64_t busy = 0;
            int ok = 1;
            for (int i = 0; i < 4; i++) { if (c.gpu_us[i] < G.base.gpu_us[i]) ok = 0; else busy += c.gpu_us[i] - G.base.gpu_us[i]; }
            if (ok) *gpu = pct(busy > wall ? wall : busy, wall);
        } else *gpu = 0;
    }
    G.base = c;
    G.have_base = 1;
}

static void fw_limits(void)
{
    if (!G.fw_arm_max) {
        G.fw_arm_max = (int)(mbox_get_max_clock(MBOX_CLK_ARM) / 1000000u);
        G.fw_arm_min = (int)(mbox_get_min_clock(MBOX_CLK_ARM) / 1000000u);
    }
    if (!G.fw_v3d_max && v3d_up()) {
        G.fw_v3d_max = (int)(mbox_get_max_clock(MBOX_CLK_V3D) / 1000000u);
        G.fw_v3d_min = (int)(mbox_get_min_clock(MBOX_CLK_V3D) / 1000000u);
    }
}

void clockgov_chore(void)
{
    uint64_t now = now_us();
    if (now < G.due_us) return;
    G.due_us = now + TICK_US;
    G.tick++;
    struct perf_cfg c;
    if (__atomic_load_n(&cfg_set, __ATOMIC_ACQUIRE)) cfg_read(&c);
    else perf_cfg_defaults(&c);
    fw_limits();
    struct perf_range r;
    perf_range_from(&r, &c, G.fw_arm_min, G.fw_arm_max, G.fw_v3d_min, G.fw_v3d_max);

    int temp = (int)mbox_get_temp();
    if (c.debug_temp_c) temp = c.debug_temp_c * 1000;
    uint32_t thr = mbox_get_throttled();
    int cpu, gpu;
    load(&cpu, &gpu);
    struct perf_gov_in in = { (uint32_t)(now / 1000u) + 1, temp, thr, cpu, gpu };
    unsigned ev = perf_gov_step(&G.g, &r, c.mode, c.back_off_c, &in);
    if (ev & PERF_EV_DOWN) G.marks |= CLOCKGOV_MARK_GOV;
    if (thr & PERF_THR_NOW) G.marks |= CLOCKGOV_MARK_FW;

    // Ask the firmware only for a change (and once at the start: the boot set the maxima).
    int arm_changed = G.g.arm != G.set_arm, v3d_changed = G.g.v3d != G.set_v3d && v3d_up();
    if (arm_changed) mbox_set_clock(MBOX_CLK_ARM, (unsigned)G.g.arm * 1000000u);
    if (v3d_changed) mbox_set_clock(MBOX_CLK_V3D, (unsigned)G.g.v3d * 1000000u);
    if ((arm_changed && G.set_arm) || (v3d_changed && G.set_v3d) || c.mode != G.last_mode || ((thr ^ G.last_thr) & (PERF_THR_NOW | PERF_THR_EVER))) {
        char line[160];
        snprintf(line, sizeof line, "perf: arm %d->%d v3d %d->%d (temp %d.%d C%s, throttled 0x%x, cpu %d%% gpu %d%%, %s %s)",
                 G.set_arm, G.g.arm, G.set_v3d, G.g.v3d, temp / 1000, (temp % 1000) / 100, c.debug_temp_c ? " FORCED" : "",
                 (unsigned)thr, cpu, gpu, perf_mode_names[c.mode], perf_state_names[G.g.state]);
        dbg_log(line);
    }
#if PERF_TEST_HOOKS
    if (c.mode == PERF_MODE_OPTIMAL && G.tick % 20 == 0) {   // dev builds: what Optimal sees, every 5 s
        char line[128];
        snprintf(line, sizeof line, "perf: load cores 1-3 %d/%d/%d%% (fg core %d) gpu %d%% -> %s arm %d v3d %d",
                 G.core_pct[1], G.core_pct[2], G.core_pct[3], G.fg, gpu, perf_state_names[G.g.state], G.g.arm, G.g.v3d);
        dbg_log(line);
    }
#endif
    if (c.debug_temp_c != G.last_dbg) {
        char line[96];
        if (c.debug_temp_c) snprintf(line, sizeof line, "perf: debug_temp_c %d: the governor uses it in place of the sensor", c.debug_temp_c);
        else snprintf(line, sizeof line, "perf: debug_temp_c off: the sensor again");
        dbg_log(line);
    }
    if (arm_changed) G.set_arm = G.g.arm;
    if (v3d_changed) G.set_v3d = G.g.v3d;
    G.last_mode = c.mode; G.last_thr = thr; G.last_dbg = c.debug_temp_c;

    struct clockgov_status *s = &G.s;
    if (G.tick & 1) {              // two firmware reads every other tick
        // get_clock_rate, not get_clock_rate_measured: on the Pi 400 the
        // measured tag still said 2000 / 599 MHz seconds after the governor had
        // set 1200 / 400 (console, 12-13; frames did slow down at once).
        s->arm_mhz = mbox_get_clock(MBOX_CLK_ARM) / 1000000u;
        s->v3d_mhz = v3d_up() ? mbox_get_clock(MBOX_CLK_V3D) / 1000000u : 0;
    }
    s->temp_mc = temp;
    s->throttled = thr;
    s->mode = c.mode; s->state = G.g.state;
    s->arm_target = G.g.arm; s->v3d_target = G.g.v3d;
    s->arm_lo = r.arm_lo; s->arm_hi = r.arm_hi; s->v3d_lo = r.v3d_lo; s->v3d_hi = r.v3d_hi;
    s->arm_ceil = G.fw_arm_max; s->v3d_ceil = G.fw_v3d_max;
    s->cpu_pct = cpu; s->gpu_pct = gpu;
    s->samples = G.tick;
    s->back_off_c = c.back_off_c;
    publish_begin();
    st_pub = *s;
    if (G.tick & 1) {
        struct clockgov_hist *h = &hist[hist_head];
        h->arm = (uint16_t)s->arm_mhz; h->v3d = (uint16_t)s->v3d_mhz;
        h->temp_dc = (uint16_t)(temp > 0 ? temp / 100 : 0);
        h->marks = G.marks; h->_pad = 0;
        G.marks = 0;
        hist_head = (hist_head + 1) % CLOCKGOV_HIST;
        if (hist_n < CLOCKGOV_HIST) hist_n++;
    }
    publish_end();
}
