// clockgov.h - the run-time clock governor on core 0 (docs/performance.md).
// The state machine is pure (src/lib/perfgov.h); this is the kernel side:
// firmware calls, the load signal, the live status and a short history for
// the performance overlay's graph. GPL-2.0-or-later.
#ifndef CLOCKGOV_H
#define CLOCKGOV_H
#include <stdint.h>
#include "../lib/perfgov.h"

// Flags (perfboot.c sets them; pin_sys_info.perf_flags carries them).
#define CLOCKGOV_F_REBOOT     (1u << 0)   // saved ceilings differ from what runs: reboot to apply
#define CLOCKGOV_F_ARMED      (1u << 1)   // a trial is set up: the next reboot tries it (tryboot)
#define CLOCKGOV_F_TRIAL      (1u << 2)   // this boot is the trial (proved once healthy)
#define CLOCKGOV_F_FAILED     (1u << 3)   // the last trial never got healthy: still on the old ceilings
#define CLOCKGOV_F_REVERTED   (1u << 4)   // crashes on an overclock: back to stock
#define CLOCKGOV_F_PROVED     (1u << 5)   // a trial was proved this boot
#define CLOCKGOV_F_NOCFG      (1u << 6)   // no plain config.txt (boot.img): ceilings can't be set

struct clockgov_status {
    uint32_t arm_mhz, v3d_mhz;     // get_clock_rate now (0 = not known / V3D off)
    int32_t  temp_mc;              // 0 = not known
    uint32_t throttled;
    int      mode, state;          // PERF_MODE_*, PERF_ST_*
    int      arm_target, v3d_target;   // what the governor asks for
    int      arm_lo, arm_hi, v3d_lo, v3d_hi;   // its range
    int      arm_ceil, v3d_ceil, ov;   // running ceilings (firmware max, config.txt over_voltage)
    int      cpu_pct, gpu_pct;     // load (busiest core 1-3, V3D), -1 = not known
    uint32_t flags;                // CLOCKGOV_F_*
    uint32_t samples;              // ticks so far
    int      back_off_c;
};

void clockgov_set_cfg(const struct perf_cfg *c);   // perfboot.c: perf.json (re)read
void clockgov_set_flags(uint32_t set, uint32_t clear);
void clockgov_set_ov(int ov);
void clockgov_chore(void);                          // core 0 chore loop (or pump on a USE_SMP<2 build)
void clockgov_status(struct clockgov_status *o);

// Two samples a second, the newest last; marks: 1 the governor stepped down, 2 the firmware throttles.
#define CLOCKGOV_HIST 160
#define CLOCKGOV_MARK_GOV 1u
#define CLOCKGOV_MARK_FW  2u
struct clockgov_hist { uint16_t arm, v3d, temp_dc; uint8_t marks, _pad; };
unsigned clockgov_history(struct clockgov_hist *out, unsigned max);   // oldest first

#endif
