// perf_overlay_sys.c - where the performance overlay's detail levels get
// their numbers on the Pi (perf_overlay.h; host tests fake this file).
// Called from perf_overlay_sample() on core 0's chore loop, one source per
// quarter second, and only at the Detail / Everything levels.
// GPL-2.0-or-later.
#include "perf_overlay.h"
#include "appthreads.h"
#include "chore.h"
#include "clockgov.h"
#include "hvs.h"
#include "kernel.h"
#include "launch_cover.h"
#include "mb.h"
#include "smp.h"
#include "spin.h"
#include "v3d.h"

static uint64_t ticks_us(uint64_t ticks)
{
    uint64_t f = read_cntfrq();
    return ticks / f * 1000000u + ticks % f * 1000000u / f;
}

void perf_src_counters(struct perf_counters *c)
{
    c->now_us = ticks_us(read_cntpct());
    c->gpu_up = v3d_perf_counters(c->gpu_us, &c->gpu_jobs, &c->pool_used, &c->pool_size);
    c->vblank_wait_us = ticks_us(hvs_vblank_wait_ticks());
    c->sys_busy_pct = chore_busy_percent();
    c->workers = appthreads_available();
    for (unsigned i = 0; i < 2; i++) c->worker_us[i] = c->workers ? ticks_us(appthreads_run_ticks(i)) : 0;
    c->cores = spin_live;
    c->fg_core = (int)spin_fg_core;
    for (unsigned i = 1; i < 4; i++) c->idle_us[i] = ticks_us(smp_idle_ticks(i));
}

// The clock governor reads the firmware on core 0 every 250 ms (clockgov.c):
// its numbers, so the overlay makes no firmware call of its own.
uint32_t perf_src_temp_mc(void) { struct clockgov_status s; clockgov_status(&s); return s.temp_mc > 0 ? (uint32_t)s.temp_mc : 0; }
uint32_t perf_src_throttled(void) { struct clockgov_status s; clockgov_status(&s); return s.throttled; }
uint32_t perf_src_clock_hz(int v3d) { struct clockgov_status s; clockgov_status(&s); return (v3d ? s.v3d_mhz : s.arm_mhz) * 1000000u; }
void perf_src_gov(struct perf_gov_view *v)
{
    struct clockgov_status s;
    clockgov_status(&s);
    v->have = s.samples > 1;
    v->mode = s.mode; v->state = s.state;
    v->arm_lo = s.arm_lo; v->arm_hi = s.arm_hi; v->v3d_lo = s.v3d_lo; v->v3d_hi = s.v3d_hi;
    v->back_off_c = s.back_off_c;
    v->arm_mhz = s.arm_mhz; v->v3d_mhz = s.v3d_mhz; v->temp_mc = s.temp_mc; v->throttled = s.throttled;
}
_Static_assert(sizeof(struct perf_hist) == sizeof(struct clockgov_hist), "the same sample");
unsigned perf_src_history(struct perf_hist *out, unsigned max)
{
    return clockgov_history((struct clockgov_hist *)(void *)out, max);
}

int perf_src_hidden(void) { return launch_cover_showing(); }
