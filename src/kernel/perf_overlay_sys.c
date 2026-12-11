// perf_overlay_sys.c - where the performance overlay's detail levels get
// their numbers on the Pi (perf_overlay.h; host tests fake this file).
// Called from perf_overlay_sample() on core 0's chore loop, one source per
// quarter second, and only at the Detail / Everything levels.
// GPL-2.0-or-later.
#include "perf_overlay.h"
#include "appthreads.h"
#include "chore.h"
#include "hvs.h"
#include "kernel.h"
#include "launch_cover.h"
#include "mb.h"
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
}

// Firmware property calls (mb.c takes L_MBOX with interrupts masked).
uint32_t perf_src_temp_mc(void) { return mbox_get_temp(); }
uint32_t perf_src_throttled(void) { return mbox_get_throttled(); }
uint32_t perf_src_clock_hz(int v3d) { return v3d ? v3d_core_clock_hz() : mbox_get_clock(MBOX_CLK_ARM); }

int perf_src_hidden(void) { return launch_cover_showing(); }
