// perf_overlay.h - the OS performance overlay (docs/performance-overlay.md):
// an OS-owned ARGB HVS plane over every game, app and the dashboard. Level
// and corner come from os_settings.h (mini-dash > Settings); developer mode
// is not required. GPL-2.0-or-later.
#ifndef PERF_OVERLAY_H
#define PERF_OVERLAY_H
#include <stdint.h>
#include "os_settings.h"

// ---- kernel entry points -----------------------------------------------------
// hvs.c build(): every display-list build. Repaints at most twice a second;
// never flips and never submits a GPU job. Off: two loads and a return.
void perf_overlay_prepare(void);
// hvs.c: a counted main-plane frame was seen latched at `ticks` (CNTPCT).
// One ring-buffer store; nothing while the level has no graph.
void perf_overlay_frame_latched(uint64_t ticks);
// Core 0's chore loop (smp.c), every pass: the slow sources for the detail
// levels, one step every 250 ms. Returns at once below PERF_LEVEL_DETAIL.
void perf_overlay_sample(void);
// The level being drawn (0 = off), its last and longest repaint in
// microseconds since that level began, and repaints since boot.
void perf_overlay_cost(uint32_t *level, uint32_t *last_us, uint32_t *max_us, uint32_t *paints);

// abi.c (PDR1, pin_dynres_abi.h): the game or screensaver on screen renders at
// a dynamic resolution, scale_x10 tenths of a percent of its full width, w x h
// now; 0 = off. A report older than 3 s is not shown.
void perf_overlay_dynres(uint32_t scale_x10, uint32_t w, uint32_t h, uint32_t min_x10);   // min_x10 0 = not told
// PDR1 report3: also the GPU's share of the frame budget (gpu_x10, 0 = not told) and flags
// (PIN_DYNRES_F_CPU_BOUND); perf_overlay_dynres_more reads them back.
void perf_overlay_dynres2(uint32_t scale_x10, uint32_t w, uint32_t h, uint32_t min_x10, uint32_t gpu_x10, uint32_t flags);
int  perf_overlay_dynres_get(uint32_t *scale_x10, uint32_t *w, uint32_t *h, uint32_t *min_x10);   // 1 = shown
void perf_overlay_dynres_more(uint32_t *gpu_x10, uint32_t *flags);

// ---- geometry (pure; test/perf_overlay_host) ---------------------------------
#define PERF_OV_SLOT      7        // hvs.c overlay slot (OV_FPS)
#define PERF_MARGIN_X     48       // 2.5 % of 1920: inside the action-safe area, the toasts' inset
#define PERF_MARGIN_Y     12       // the old badge's: the compact levels (38 px) end above the dashboard's header row at 54
#define PERF_GAP          12       // kept clear of another OS plane
#define PERF_MAX_W        580      // the strip with its clocks text
#define PERF_MAX_PIXELS   (340 * 588)      // the full level with its clock graph, Governor, Resolution and Dynamic rows
struct perf_rect { int x, y, w, h; };
void perf_overlay_size(int level, int *w, int *h);
// The same with the dynamic resolution row (detail and full levels) when dynres.
void perf_overlay_size_dyn(int level, int dynres, int *w, int *h);
// Where a w x h overlay goes on a sw x sh screen: its corner at the safe-area
// margin, moved clear of the other OS planes in ob[0..n) (down / up past a
// card, sideways past a full-height panel). 1 = *x,*y set and inside the safe
// area; 0 = no room (the overlay is hidden for that build).
int  perf_overlay_place(int corner, int w, int h, int sw, int sh,
                        const struct perf_rect *ob, int n, int *x, int *y);

// ---- frame-time ring ---------------------------------------------------------
#define PERF_RING 128              // latched-frame intervals kept (2.1 s at 60 fps)
struct perf_frames {
    uint32_t us[PERF_RING];        // interval between consecutive latched frames
    unsigned head, count;          // head = next write
    uint64_t last;                 // CNTPCT of the last latch, 0 = none
};
void perf_frames_push(struct perf_frames *f, uint64_t ticks, uint64_t freq);
// i = 0 is the newest; i < count.
void perf_frames_break(struct perf_frames *f);
uint32_t perf_frames_at(const struct perf_frames *f, unsigned i);
void perf_frames_stats(const struct perf_frames *f, unsigned n, uint32_t *min_us, uint32_t *avg_us, uint32_t *max_us);

// ---- slow sources (perf_overlay_sys.c on the Pi; host tests fake them) -------
struct perf_counters {
    uint64_t now_us;
    int      gpu_up;
    uint64_t gpu_us[4];            // software-observed phase time: bin, render, compute, cache cleans
    uint64_t gpu_jobs;             // completed control-list + compute jobs
    uint32_t pool_used, pool_size; // GPU buffer pool, bytes
    uint64_t vblank_wait_us;       // foreground time inside the OS's wait-for-latch loop
    int      sys_busy_pct;         // core 0 chore loop, last second; -1 = not running
    int      workers;              // 1 = worker_us is counted (app-thread cores 2 and 3)
    uint64_t worker_us[2];         // time those cores ran an app worker thread
    int      cores;                // 1 = idle_us and fg_core are known (secondary cores running)
    int      fg_core;              // the core the foreground thread runs on (1: a game, 3: the system side)
    uint64_t idle_us[4];           // time each core slept in WFE with nothing to do (cores 1-3)
};
void     perf_src_counters(struct perf_counters *c);
uint32_t perf_src_temp_mc(void);            // firmware SoC temperature, 0 = no answer
uint32_t perf_src_throttled(void);          // firmware get_throttled bits
uint32_t perf_src_clock_hz(int v3d);        // 0 ARM, 1 V3D; 0 = no answer
int      perf_src_hidden(void);             // 1 while launch artwork owns the screen
// The clock governor (clockgov.h; docs/performance.md): its live view and its
// history, two samples a second, oldest first. No firmware call: the governor
// already made them on core 0.
struct perf_gov_view {
    int      have;                 // the governor has ticked
    int      mode, state;          // PERF_MODE_*, PERF_ST_* (src/lib/perfgov.h)
    int      arm_lo, arm_hi, v3d_lo, v3d_hi, back_off_c;
    uint32_t arm_mhz, v3d_mhz;     // measured; 0 = not known
    int      temp_mc;
    uint32_t throttled;
};
#define PERF_HIST 160
#define PERF_HIST_GOV 1u           // marks: the governor stepped down
#define PERF_HIST_FW  2u           //        the firmware throttles / under-voltage
struct perf_hist { uint16_t arm, v3d, temp_dc; uint8_t marks, _pad; };
void     perf_src_gov(struct perf_gov_view *v);
unsigned perf_src_history(struct perf_hist *out, unsigned max);

// What the detail levels show; -1 / 0 mean "no value" (drawn as "--").
struct perf_sample {
    int      have;                 // a full counter window has been measured
    int      gpu_up;
    int      gpu_busy_x10, gpu_bin_x10, gpu_render_x10, gpu_compute_x10;
    uint32_t gpu_jobs_s;
    uint32_t pool_used_kb, pool_size_kb;
    int      sys_pct, main_pct, worker_pct[2];
    int      fg_core;              // 0 = unknown: the rows fall back to main / worker times
    int      core_pct[4];          // real busy share of cores 1-3 (100 - idle, minus the vblank wait on the fg core)
    uint32_t temp_mc;              // 0 = none
    int      have_throttled;
    uint32_t throttled;
    uint32_t arm_mhz, v3d_mhz;     // 0 = none
};
void perf_overlay_sample_read(struct perf_sample *out);

#endif
