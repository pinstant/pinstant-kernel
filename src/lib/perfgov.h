// perfgov.h - overclock ceilings, their safety limits and presets, and the
// run-time clock governor's state machine (docs/performance.md).
//
// Pure: no I/O, no firmware calls. The kernel side (src/kernel/perfgov.c,
// perfboot.c) feeds it the temperature, get_throttled bits and load, and does
// what it says. Host-tested in test/perf_gov_host. GPL-2.0-or-later.
#ifndef LIB_PERFGOV_H
#define LIB_PERFGOV_H
#include <stdint.h>
#include <string.h>

// ---- ceilings (config.txt) ----------------------------------------------------
// Pi 4 / Pi 400 (BCM2711 C0) stock clocks. Hard limits: force_turbo is never
// written (with over_voltage > 6 it burns the Pi 4's warranty OTP bit), so
// over_voltage stops at 6; 2147 MHz is the firmware's Pi 4 ARM maximum; V3D
// overclocks stop being stable around 750 MHz.
#define PERF_ARM_STOCK   1800
#define PERF_V3D_STOCK   500
#define PERF_ARM_LIMIT   2147
#define PERF_V3D_LIMIT   750
#define PERF_OV_LIMIT    6
#define PERF_STEP_MHZ    25        // ceilings are rounded to this

struct perf_ceil { int arm, v3d, ov; };    // MHz, MHz, over_voltage steps

enum { PERF_PRESET_STOCK, PERF_PRESET_MILD, PERF_PRESET_HIGH, PERF_PRESET_CUSTOM, PERF_PRESET_N };
static const char *const perf_preset_names[PERF_PRESET_N] = { "stock", "mild", "high", "custom" };
// James, 2026-12-13: the aggressive set.
static const struct perf_ceil perf_presets[PERF_PRESET_CUSTOM] = {
    { PERF_ARM_STOCK, PERF_V3D_STOCK, 0 },
    { 2000, 600, 6 },
    { 2100, 700, 6 },
};

static inline int perf_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// Inside the hard limits and never below stock (the governor's minimum is
// how to run slower). 2147 is kept as it is; anything else is rounded down to
// 25 MHz. Returns 1 when the result is stock (no block in config.txt).
static inline int perf_ceil_clamp(struct perf_ceil *c)
{
    c->arm = perf_clampi(c->arm, PERF_ARM_STOCK, PERF_ARM_LIMIT);
    if (c->arm != PERF_ARM_LIMIT) c->arm -= c->arm % PERF_STEP_MHZ;
    c->v3d = perf_clampi(c->v3d, PERF_V3D_STOCK, PERF_V3D_LIMIT);
    c->v3d -= c->v3d % PERF_STEP_MHZ;
    c->ov = perf_clampi(c->ov, 0, PERF_OV_LIMIT);
    return c->arm == PERF_ARM_STOCK && c->v3d == PERF_V3D_STOCK && c->ov == 0;
}
static inline int perf_ceil_eq(const struct perf_ceil *a, const struct perf_ceil *b)
{
    return a->arm == b->arm && a->v3d == b->v3d && a->ov == b->ov;
}
static inline int perf_ceil_is_stock(const struct perf_ceil *c)
{
    return c->arm == PERF_ARM_STOCK && c->v3d == PERF_V3D_STOCK && c->ov == 0;
}

// ---- boot-loop protection (perfboot.c does the I/O) ---------------------------
// New ceilings reach config.txt only after a firmware tryboot booted them and
// this kernel ran healthy on them (docs/performance.md "Boot-loop protection").
// system/perf.trial holds "armed a v o" (set up; the next reboot tries it) or
// "running a v o" (the reboot that tries it is on its way / under way).
enum { PERF_TRIAL_NONE, PERF_TRIAL_ARMED, PERF_TRIAL_RUNNING };
#define PERF_CRASH_LIMIT 2         // bad boots in a row on an overclock: back to stock

// Early in boot (the system drive is up, before the shell).
struct perf_boot_early_in {
    int tryboot;                   // the firmware booted tryboot.txt
    int trial;                     // PERF_TRIAL_*
    struct perf_ceil trial_ceil;
    struct perf_ceil running;      // config.txt's block (stock if none)
    int prev_known, prev_bad;      // the last boot's end is known / was a crash, hang or watchdog reset
    int crashes;                   // from system/perf.state
};
struct perf_boot_early_out {
    int is_trial;                  // this boot tries trial_ceil: prove it once healthy
    int trial_failed;              // trial_ceil never got healthy: remember it as bad, undo the trial files
    int revert;                    // crashes: config.txt (and tryboot.txt) back to stock, running as bad
    int crashes;                   // the new count
};
static inline void perf_boot_early(const struct perf_boot_early_in *in, struct perf_boot_early_out *o)
{
    memset(o, 0, sizeof *o);
    o->crashes = in->crashes;
    if (in->trial == PERF_TRIAL_RUNNING) {
        if (in->tryboot) { o->is_trial = 1; o->crashes = 0; return; }   // running on trial_ceil (tryboot.txt)
        o->trial_failed = 1;      // a normal boot after the trial reboot: it hung, crashed or was switched off first
    }
    if (perf_ceil_is_stock(&in->running) || !in->prev_known) return;   // a cold power-up says nothing
    o->crashes = in->prev_bad ? in->crashes + 1 : 0;
    if (o->crashes >= PERF_CRASH_LIMIT) { o->revert = 1; o->crashes = 0; }
}

// Once healthy (the shell up 30 s): what to do about the ceilings.
enum { PERF_ACT_NONE, PERF_ACT_PROVE, PERF_ACT_ARM, PERF_ACT_DISARM, PERF_ACT_STOCK };
struct perf_boot_late_in {
    int is_trial;
    int trial;                     // PERF_TRIAL_* (as it stands now)
    struct perf_ceil trial_ceil;
    struct perf_ceil running;      // config.txt's block
    struct perf_ceil wanted;       // perf.json (clamped)
    int have_bad;
    struct perf_ceil bad;          // ceilings that failed (a trial or the crash guard)
};
static inline int perf_boot_late(const struct perf_boot_late_in *in)
{
    if (in->is_trial) return PERF_ACT_PROVE;                 // trial_ceil -> config.txt
    int same_bad = in->have_bad && perf_ceil_eq(&in->wanted, &in->bad);
    if (in->trial == PERF_TRIAL_ARMED) {                     // armed but not rebooted yet
        if (perf_ceil_eq(&in->wanted, &in->trial_ceil)) return PERF_ACT_NONE;
        return PERF_ACT_DISARM;                              // the choice changed: undo; the next pass arms the new one
    }
    if (perf_ceil_eq(&in->wanted, &in->running)) return PERF_ACT_NONE;
    if (perf_ceil_is_stock(&in->wanted)) return PERF_ACT_STOCK;   // back to stock is always safe: straight in
    if (same_bad) return PERF_ACT_NONE;                      // failed before: not again until the choice changes
    return PERF_ACT_ARM;
}

// ---- governor ------------------------------------------------------------------
enum { PERF_MODE_OFF, PERF_MODE_PROTECT, PERF_MODE_OPTIMAL };
static const char *const perf_mode_names[3] = { "off", "protection", "optimal" };

#define PERF_BACK_OFF_DEFAULT 75   // °C: step down from here
#define PERF_BACK_OFF_MIN     65
#define PERF_BACK_OFF_MAX     80
#define PERF_HARD_MARGIN      5    // back_off + 5: straight to the minimum
#define PERF_COOL_MARGIN      5    // back_off - 5 for PERF_COOL_MS: step back up
#define PERF_COOL_MS          3000
#define PERF_UP_GAP_MS        1000 // thermal recovery: one step a second
#define PERF_DOWN_GAP_MS      500  // thermal back-off: one step per half second
#define PERF_ARM_STEP         100
#define PERF_V3D_STEP         50
#define PERF_ARM_MIN_DEFAULT  1200
#define PERF_V3D_MIN_DEFAULT  400
#define PERF_ARM_FLOOR        600  // what a range minimum may go down to
#define PERF_V3D_FLOOR        250
// Optimal, each clock on its own (the CPU from the busiest core, the GPU from
// the V3D): busy is measured at the clock it runs at. Back to the top at once
// when it is >= PERF_BUSY_PCT there; down to the minimum once the same work
// would still leave room there (busy x clock / minimum <= PERF_FITS_PCT) for
// PERF_QUIET_MS. At the minimum such work reads <= PERF_FITS_PCT, well under
// PERF_BUSY_PCT: no flapping. Idle dashboard (12-13, Pi 400, stock): busiest
// core ~21 %, V3D ~50 % (its blur, 60 fps) -> 1200 / 400 MHz, at ~32 % / ~62 %.
#define PERF_BUSY_PCT   85
#define PERF_FITS_PCT   65
#define PERF_QUIET_MS   3000
// get_throttled "now" bits: 0 under-voltage, 1 ARM frequency capped,
// 2 throttled, 3 soft temperature limit. 16..19 are the same, since boot.
#define PERF_THR_NOW    0xFu
#define PERF_THR_EVER   0xF0000u

// The settings (system/config/perf.json), after perf_cfg_clamp().
struct perf_cfg {
    int preset;                    // PERF_PRESET_*
    struct perf_ceil ceil;         // wanted ceilings (stock = no block)
    int mode;                      // PERF_MODE_*
    int arm_min, arm_max;          // governor range, MHz (max 0 = the ceiling)
    int v3d_min, v3d_max;
    int back_off_c;
    int debug_temp_c;              // 0 = the sensor; else this temperature (tests)
};

static inline void perf_cfg_defaults(struct perf_cfg *c)
{
    memset(c, 0, sizeof *c);
    c->preset = PERF_PRESET_STOCK;
    c->ceil = perf_presets[PERF_PRESET_STOCK];
    c->mode = PERF_MODE_PROTECT;   // James: Protection for every console
    c->arm_min = PERF_ARM_MIN_DEFAULT;
    c->v3d_min = PERF_V3D_MIN_DEFAULT;
    c->back_off_c = PERF_BACK_OFF_DEFAULT;
}

// Every field inside its limits; a named preset wins over the stored numbers.
static inline void perf_cfg_clamp(struct perf_cfg *c)
{
    if (c->preset < 0 || c->preset >= PERF_PRESET_N) c->preset = PERF_PRESET_STOCK;
    if (c->preset != PERF_PRESET_CUSTOM) c->ceil = perf_presets[c->preset];
    perf_ceil_clamp(&c->ceil);
    if (c->mode < PERF_MODE_OFF || c->mode > PERF_MODE_OPTIMAL) c->mode = PERF_MODE_PROTECT;
    c->arm_min = perf_clampi(c->arm_min ? c->arm_min : PERF_ARM_MIN_DEFAULT, PERF_ARM_FLOOR, PERF_ARM_LIMIT);
    c->v3d_min = perf_clampi(c->v3d_min ? c->v3d_min : PERF_V3D_MIN_DEFAULT, PERF_V3D_FLOOR, PERF_V3D_LIMIT);
    c->arm_max = c->arm_max ? perf_clampi(c->arm_max, c->arm_min, PERF_ARM_LIMIT) : 0;
    c->v3d_max = c->v3d_max ? perf_clampi(c->v3d_max, c->v3d_min, PERF_V3D_LIMIT) : 0;
    c->back_off_c = perf_clampi(c->back_off_c ? c->back_off_c : PERF_BACK_OFF_DEFAULT, PERF_BACK_OFF_MIN, PERF_BACK_OFF_MAX);
    c->debug_temp_c = perf_clampi(c->debug_temp_c, 0, 100);
}

#ifdef LIB_JSON_H
// system/config/perf.json (the dashboard writes it; docs/performance.md):
//   { "preset": "mild", "arm_freq": 2000, "v3d_freq": 600, "over_voltage": 6,
//     "governor": "protection", "arm_min": 1200, "arm_max": 0, "v3d_min": 400,
//     "v3d_max": 0, "back_off_c": 75 }
// arm_freq / v3d_freq / over_voltage are read for "custom" only. Missing or
// bad keys keep the defaults; the result is clamped. -1 = not JSON (defaults).
static inline int perf_cfg_from_json(const char *js, size_t n, struct perf_cfg *c)
{
    perf_cfg_defaults(c);
    if (!js || !n) return -1;
    json_tok_t t[48];
    int nt = json_parse(js, n, t, 48);
    if (nt <= 0 || t[0].type != JSON_OBJ) { perf_cfg_clamp(c); return -1; }
    char s[24];
    int64_t v;
    if (json_get_str(js, t, nt, 0, "preset", s, sizeof s) >= 0)
        for (int i = 0; i < PERF_PRESET_N; i++) if (!strcmp(s, perf_preset_names[i])) c->preset = i;
    if (json_get_str(js, t, nt, 0, "governor", s, sizeof s) >= 0)
        for (int i = 0; i < 3; i++) if (!strcmp(s, perf_mode_names[i])) c->mode = i;
    if (!json_get_int(js, t, nt, 0, "arm_freq", &v) && v > 0 && v < 100000) c->ceil.arm = (int)v;
    if (!json_get_int(js, t, nt, 0, "v3d_freq", &v) && v > 0 && v < 100000) c->ceil.v3d = (int)v;
    if (!json_get_int(js, t, nt, 0, "over_voltage", &v) && v >= 0 && v < 100) c->ceil.ov = (int)v;
    if (!json_get_int(js, t, nt, 0, "arm_min", &v) && v >= 0 && v < 100000) c->arm_min = (int)v;
    if (!json_get_int(js, t, nt, 0, "arm_max", &v) && v >= 0 && v < 100000) c->arm_max = (int)v;
    if (!json_get_int(js, t, nt, 0, "v3d_min", &v) && v >= 0 && v < 100000) c->v3d_min = (int)v;
    if (!json_get_int(js, t, nt, 0, "v3d_max", &v) && v >= 0 && v < 100000) c->v3d_max = (int)v;
    if (!json_get_int(js, t, nt, 0, "back_off_c", &v) && v >= 0 && v < 200) c->back_off_c = (int)v;
    if (!json_get_int(js, t, nt, 0, "debug_temp_c", &v) && v >= 0 && v < 200) c->debug_temp_c = (int)v;
    perf_cfg_clamp(c);
    return 0;
}
#endif

// The range the governor works in: the settings inside what the firmware
// reports (fw_*: get_min/max_clock_rate in MHz; 0 = not known).
struct perf_range { int arm_lo, arm_hi, v3d_lo, v3d_hi; };
static inline void perf_range_from(struct perf_range *r, const struct perf_cfg *c,
                                   int fw_arm_min, int fw_arm_max, int fw_v3d_min, int fw_v3d_max)
{
    int ahi = fw_arm_max > 0 ? fw_arm_max : c->ceil.arm, vhi = fw_v3d_max > 0 ? fw_v3d_max : c->ceil.v3d;
    r->arm_hi = c->arm_max && c->arm_max < ahi ? c->arm_max : ahi;
    r->v3d_hi = c->v3d_max && c->v3d_max < vhi ? c->v3d_max : vhi;
    r->arm_lo = perf_clampi(c->arm_min, fw_arm_min > 0 ? fw_arm_min : 0, r->arm_hi);
    r->v3d_lo = perf_clampi(c->v3d_min, fw_v3d_min > 0 ? fw_v3d_min : 0, r->v3d_hi);
}

enum { PERF_ST_OFF, PERF_ST_MAX, PERF_ST_IDLE, PERF_ST_RECOVER, PERF_ST_WARM, PERF_ST_HOT, PERF_ST_PROTECT, PERF_ST_N };
static const char *const perf_state_names[PERF_ST_N] = { "OFF", "MAX", "IDLE", "RECOVER", "WARM", "HOT", "PROTECT" };

// What changed in a step (perf_gov_step's return), for the log and the overlay.
#define PERF_EV_CHANGED   1u       // arm or v3d moved
#define PERF_EV_DOWN      2u       // the thermal cap went down (governor back-off)
#define PERF_EV_FW        4u       // the firmware reports throttling / under-voltage now
#define PERF_EV_UP        8u       // the thermal cap went up (recovery)
#define PERF_EV_IDLE      16u      // Optimal: dropped for quiet
#define PERF_EV_LOAD      32u      // Optimal: back to full for load

struct perf_gov {
    int arm, v3d;                  // the clocks to set, MHz (0 = not started)
    int cap_arm, cap_v3d;          // thermal cap
    int want_arm, want_v3d;        // load target (Optimal)
    int state;
    uint32_t calm_since, quiet_since, last_down, last_up;   // ms; 0 = not running
    uint32_t quiet_v3d;            // quiet_since for the GPU (quiet_since is the CPU's)
    int started;
};

struct perf_gov_in {
    uint32_t now_ms;               // never 0 (callers add 1)
    int temp_mc;                   // <= 0: unknown (no thermal step)
    uint32_t throttled;            // get_throttled
    int cpu_pct, gpu_pct;          // busiest core and V3D, 0..100; < 0 unknown
};

static inline int perf_mini(int a, int b) { return a < b ? a : b; }

// Optimal, one clock: busy (0..100) was measured at clock cur (MHz).
static inline unsigned perf_load_one(int *want, uint32_t *quiet, int cur, int lo, int hi, int busy, uint32_t now)
{
    if (busy >= PERF_BUSY_PCT) {
        *quiet = 0;
        if (*want < hi) { *want = hi; return PERF_EV_LOAD; }
        return 0;
    }
    if (lo > 0 && (long)busy * cur <= (long)PERF_FITS_PCT * lo) {
        if (!*quiet) *quiet = now;
        else if (now - *quiet >= PERF_QUIET_MS && *want > lo) { *want = lo; return PERF_EV_IDLE; }
    } else *quiet = 0;                        // in between: hold what it has
    return 0;
}

static inline unsigned perf_gov_step(struct perf_gov *g, const struct perf_range *r, int mode, int back_off_c,
                                     const struct perf_gov_in *in)
{
    unsigned ev = 0;
    uint32_t now = in->now_ms;
    int old_arm = g->arm, old_v3d = g->v3d;
    if (!g->started) {
        memset(g, 0, sizeof *g);
        g->started = 1;
        g->cap_arm = g->want_arm = r->arm_hi;
        g->cap_v3d = g->want_v3d = r->v3d_hi;
        g->calm_since = now;
    }
    // a range change: keep the caps inside it
    g->cap_arm = perf_clampi(g->cap_arm, r->arm_lo, r->arm_hi);
    g->cap_v3d = perf_clampi(g->cap_v3d, r->v3d_lo, r->v3d_hi);
    g->want_arm = perf_clampi(g->want_arm, r->arm_lo, r->arm_hi);
    g->want_v3d = perf_clampi(g->want_v3d, r->v3d_lo, r->v3d_hi);
    if (mode == PERF_MODE_OFF) {
        g->cap_arm = g->want_arm = r->arm_hi;
        g->cap_v3d = g->want_v3d = r->v3d_hi;
        g->state = PERF_ST_OFF;
    } else {
        int t = in->temp_mc;
        int back = back_off_c * 1000, hard = (back_off_c + PERF_HARD_MARGIN) * 1000, cool = (back_off_c - PERF_COOL_MARGIN) * 1000;
        int thermal = 0;           // 0 none, 1 warm, 2 hot, 3 protect
        if (in->throttled & PERF_THR_NOW) {
            ev |= PERF_EV_FW;
            if (g->cap_arm > r->arm_lo || g->cap_v3d > r->v3d_lo) ev |= PERF_EV_DOWN;
            g->cap_arm = r->arm_lo; g->cap_v3d = r->v3d_lo;
            g->calm_since = now; g->last_down = now;
            thermal = 3;
        } else if (t > 0 && t >= hard) {
            if (g->cap_arm > r->arm_lo || g->cap_v3d > r->v3d_lo) ev |= PERF_EV_DOWN;
            g->cap_arm = r->arm_lo; g->cap_v3d = r->v3d_lo;
            g->calm_since = now; g->last_down = now;
            thermal = 2;
        } else if (t > 0 && t >= back) {
            if (!g->last_down || now - g->last_down >= PERF_DOWN_GAP_MS) {
                int a = g->cap_arm - PERF_ARM_STEP, v = g->cap_v3d - PERF_V3D_STEP;
                a = a < r->arm_lo ? r->arm_lo : a; v = v < r->v3d_lo ? r->v3d_lo : v;
                if (a != g->cap_arm || v != g->cap_v3d) ev |= PERF_EV_DOWN;
                g->cap_arm = a; g->cap_v3d = v;
                g->last_down = now;
            }
            g->calm_since = now;
            thermal = 1;
        } else if (t <= 0 || t <= cool) {
            if ((g->cap_arm < r->arm_hi || g->cap_v3d < r->v3d_hi) && now - g->calm_since >= PERF_COOL_MS &&
                (!g->last_up || now - g->last_up >= PERF_UP_GAP_MS)) {
                g->cap_arm = perf_mini(g->cap_arm + PERF_ARM_STEP, r->arm_hi);
                g->cap_v3d = perf_mini(g->cap_v3d + PERF_V3D_STEP, r->v3d_hi);
                g->last_up = now;
                ev |= PERF_EV_UP;
            }
        } else g->calm_since = now;              // between cool and back-off: hold
        // load (Optimal): full clocks at once on load, the minimum after a quiet spell
        if (mode == PERF_MODE_OPTIMAL && in->cpu_pct >= 0) {
            ev |= perf_load_one(&g->want_arm, &g->quiet_since, old_arm ? old_arm : r->arm_hi, r->arm_lo, r->arm_hi, in->cpu_pct, now);
            if (in->gpu_pct >= 0)
                ev |= perf_load_one(&g->want_v3d, &g->quiet_v3d, old_v3d ? old_v3d : r->v3d_hi, r->v3d_lo, r->v3d_hi, in->gpu_pct, now);
            else { g->want_v3d = r->v3d_hi; g->quiet_v3d = 0; }
        } else {
            g->want_arm = r->arm_hi; g->want_v3d = r->v3d_hi;
            g->quiet_since = g->quiet_v3d = 0;
        }
        g->state = thermal == 3 ? PERF_ST_PROTECT : thermal == 2 ? PERF_ST_HOT : thermal == 1 ? PERF_ST_WARM
                 : (g->cap_arm < r->arm_hi || g->cap_v3d < r->v3d_hi) ? PERF_ST_RECOVER
                 : (g->want_arm < r->arm_hi || g->want_v3d < r->v3d_hi) ? PERF_ST_IDLE : PERF_ST_MAX;
    }
    g->arm = perf_mini(g->cap_arm, g->want_arm);
    g->v3d = perf_mini(g->cap_v3d, g->want_v3d);
    if (g->arm != old_arm || g->v3d != old_v3d) ev |= PERF_EV_CHANGED;
    return ev;
}

#endif
