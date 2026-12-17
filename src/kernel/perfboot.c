// perfboot.c - overclock ceilings on the system drive: perf.json in, the
// managed block in config.txt / tryboot.txt out, proved by a firmware tryboot
// first, with the crash guard (docs/performance.md "Boot-loop protection").
// The decisions are pure (src/lib/perfgov.h, host-tested); this file does the
// reads and atomic writes. Runs on the foreground (sysboot), never on core 0.
// GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../lib/json.h"          // first: perfgov.h then has perf_cfg_from_json
#include "perfboot.h"
#include "clockgov.h"
#include "sysboot.h"
#include "sysdrive.h"
#include "storage_int.h"
#include "klog.h"
#include "kernel.h"
#include "../lib/bootcfg.h"

#define P_CONFIG  SYS_DRV "/config.txt"
#define P_TRYBOOT SYS_DRV "/tryboot.txt"
#define P_TRIAL   SYS_DRV "/system/perf.trial"
#define P_BAK     SYS_DRV "/system/perf.tryboot.bak"
#define P_STATE   SYS_DRV "/system/perf.state"
#if PERF_TEST_HOOKS
#define P_SIMCRASH SYS_DRV "/system/perf.simcrash"   // test hook: count N boots as after a crash
#endif
#define P_JSON    SYS_DRV "/system/config/perf.json"
#define CLEAN_MS  (10u * 60u * 1000u)        // this long up: the crash count starts again

static struct {
    int ready;                     // early() ran with the drive up
    int nocfg;                     // boot.img / no config.txt: hands off
    int is_trial;
    int trial;                     // PERF_TRIAL_*
    struct perf_ceil trial_ceil;
    struct perf_ceil booted;       // what the firmware booted with
    struct perf_ceil file;         // config.txt's block now
    int crashes;
    int have_bad, bad_kind;        // 1 a failed trial, 2 reverted for crashes
    struct perf_ceil bad;
    int force_stock;               // reverted this boot: the governor keeps to stock clocks
    uint32_t json_gen, json_seen;
    int json_read;
    struct perf_cfg cfg;
    int late_done, clean_done;
} pb;

static int ms_up(void) { return (int)(read_cntpct() * 1000ULL / read_cntfrq()); }

static int parse_ceil(const char *s, struct perf_ceil *c)
{
    return sscanf(s, "%d %d %d", &c->arm, &c->v3d, &c->ov) == 3 ? 0 : -1;
}

static void read_trial(void)
{
    size_t n;
    char *t = st_exists(P_TRIAL) ? st_read_file(P_TRIAL, 128, &n) : 0;
    pb.trial = PERF_TRIAL_NONE;
    if (t) {
        if (!strncmp(t, "armed ", 6) && !parse_ceil(t + 6, &pb.trial_ceil)) pb.trial = PERF_TRIAL_ARMED;
        else if (!strncmp(t, "running ", 8) && !parse_ceil(t + 8, &pb.trial_ceil)) pb.trial = PERF_TRIAL_RUNNING;
        perf_ceil_clamp(&pb.trial_ceil);
    }
    free(t);
}

static int write_trial(const char *word)
{
    char b[64];
    int n = snprintf(b, sizeof b, "%s %d %d %d\n", word, pb.trial_ceil.arm, pb.trial_ceil.v3d, pb.trial_ceil.ov);
    return st_write_atomic(P_TRIAL, b, (size_t)n);
}

static void read_state(void)
{
    size_t n;
    char *t = st_exists(P_STATE) ? st_read_file(P_STATE, 256, &n) : 0;
    pb.crashes = 0; pb.have_bad = 0;
    if (t) {
        const char *c = strstr(t, "crashes ");
        if (c) pb.crashes = atoi(c + 8);
        const char *b = strstr(t, "bad ");
        if (b && sscanf(b + 4, "%d %d %d %d", &pb.bad.arm, &pb.bad.v3d, &pb.bad.ov, &pb.bad_kind) == 4) pb.have_bad = 1;
    }
    free(t);
}

static void write_state(void)
{
    char b[128];
    int n = snprintf(b, sizeof b, "crashes %d\n", pb.crashes);
    if (pb.have_bad) n += snprintf(b + n, sizeof b - n, "bad %d %d %d %d\n", pb.bad.arm, pb.bad.v3d, pb.bad.ov, pb.bad_kind);
    st_write_atomic(P_STATE, b, (size_t)n);
}

// path's file with the block set to c, written atomically. 0 = written or
// nothing to change, < 0 = failed (the file is as it was).
static int set_block(const char *path, const char *src, const struct perf_ceil *c)
{
    size_t n = 0;
    char *in = st_exists(src) ? st_read_file(src, 16384, &n) : 0;
    if (!in) return -1;
    char *out = malloc(n + 512);
    int r = -1;
    if (out) {
        size_t m = bootcfg_set_perf(in, n, c, out, n + 512);
        if (m) r = st_write_atomic(path, out, m);
        else {
            struct perf_ceil now;
            bootcfg_get_perf(in, n, &now);
            perf_ceil_clamp(&now);
            struct perf_ceil w = *c;
            perf_ceil_clamp(&w);
            r = perf_ceil_eq(&now, &w) ? (strcmp(path, src) ? st_write_atomic(path, in, n) : 0) : -1;
        }
    }
    free(out); free(in);
    return r;
}

static int copy_file(const char *from, const char *to)
{
    size_t n = 0;
    char *b = st_read_file(from, 16384, &n);
    if (!b) return -1;
    int r = st_write_atomic(to, b, n);
    free(b);
    return r;
}

// The trial's files undone: tryboot.txt as it was before the trial.
static void undo_trial_files(void)
{
    if (st_exists(P_BAK)) {
        int r = copy_file(P_BAK, P_TRYBOOT);
        sysboot_log("perf: tryboot.txt restored from before the trial: %d", r);
        if (!r) f_unlink(P_BAK);
    }
    f_unlink(P_TRIAL);
    pb.trial = PERF_TRIAL_NONE;
}

static void push_cfg(void)
{
    struct perf_cfg c = pb.cfg;
    if (pb.force_stock) { c.arm_max = PERF_ARM_STOCK; c.v3d_max = PERF_V3D_STOCK; perf_cfg_clamp(&c); }
    clockgov_set_cfg(&c);
}

static void update_flags(void)
{
    uint32_t f = 0;
    if (pb.nocfg) f |= CLOCKGOV_F_NOCFG;
    if (pb.is_trial) f |= CLOCKGOV_F_TRIAL;
    if (pb.trial == PERF_TRIAL_ARMED) f |= CLOCKGOV_F_ARMED;
    int bad_now = pb.have_bad && perf_ceil_eq(&pb.cfg.ceil, &pb.bad);
    if (bad_now) f |= pb.bad_kind == 2 ? CLOCKGOV_F_REVERTED : CLOCKGOV_F_FAILED;
    if (!pb.nocfg && !bad_now && !perf_ceil_eq(&pb.cfg.ceil, &pb.booted)) f |= CLOCKGOV_F_REBOOT;
    clockgov_set_flags(f, ~(f | CLOCKGOV_F_PROVED));
}

int perfboot_early(int fw_tryboot)
{
    memset(&pb, 0, sizeof pb);
    perf_cfg_defaults(&pb.cfg);
    pb.json_gen = 1;
    if (!sysdrive_mounted()) return 0;
    pb.ready = 1;
    size_t n = 0;
    char *cfg = st_exists(P_CONFIG) ? st_read_file(P_CONFIG, 16384, &n) : 0;
    pb.nocfg = !cfg || strstr(cfg, "boot_ramdisk=1") != 0;
    bootcfg_get_perf(cfg, n, &pb.file);
    free(cfg);
    pb.booted = pb.file;
    if (pb.nocfg) { sysboot_log("perf: no plain config.txt (boot.img): ceilings are left alone"); update_flags(); return 0; }
    read_trial();
    read_state();
    uint64_t head, end_ms;
    uint32_t kflags = 0, seq;
    int prev_known = klog_prev_info(&head, &kflags, &seq, &end_ms) != 0;
#if PERF_TEST_HOOKS
    // Test hook (docs/performance.md "Console test"): system/perf.simcrash = N
    // makes the next N boots count the boot before as a crash, so the crash
    // guard can be exercised without crashing a console. One less each boot.
    {
        size_t sn = 0;
        char *sc = st_exists(P_SIMCRASH) ? st_read_file(P_SIMCRASH, 32, &sn) : 0;
        if (sc) {
            int left = atoi(sc);
            free(sc);
            if (left > 0) {
                prev_known = 1; kflags = 0;
                sysboot_log("perf: TEST system/perf.simcrash: counting the previous boot as a crash (%d left after this)", left - 1);
                char b[16];
                int bn = snprintf(b, sizeof b, "%d\n", left - 1);
                if (left > 1) st_write_atomic(P_SIMCRASH, b, (size_t)bn); else f_unlink(P_SIMCRASH);
            } else f_unlink(P_SIMCRASH);
        }
    }
#endif
    struct perf_boot_early_in in = { fw_tryboot, pb.trial, pb.trial_ceil, pb.file, prev_known,
                                     prev_known && !(kflags & KLOG_F_REBOOT), pb.crashes };
    struct perf_boot_early_out o;
    perf_boot_early(&in, &o);
    int dirty = o.crashes != pb.crashes;
    pb.crashes = o.crashes;
    if (o.is_trial) {
        pb.is_trial = 1;
        pb.booted = pb.trial_ceil;
        sysboot_log("perf: TRIAL boot of arm_freq=%d v3d_freq=%d over_voltage=%d (tryboot.txt); kept once healthy",
                    pb.trial_ceil.arm, pb.trial_ceil.v3d, pb.trial_ceil.ov);
    }
    if (o.trial_failed) {
        sysboot_log("perf: the trial of arm_freq=%d v3d_freq=%d over_voltage=%d never got healthy: still on the old ceilings",
                    pb.trial_ceil.arm, pb.trial_ceil.v3d, pb.trial_ceil.ov);
        pb.have_bad = 1; pb.bad = pb.trial_ceil; pb.bad_kind = 1; dirty = 1;
        undo_trial_files();
    }
    if (o.revert) {
        struct perf_ceil stock = perf_presets[PERF_PRESET_STOCK];
        int r1 = set_block(P_CONFIG, P_CONFIG, &stock), r2 = set_block(P_TRYBOOT, P_TRYBOOT, &stock);
        sysboot_log("perf: %d bad boots in a row on arm_freq=%d v3d_freq=%d over_voltage=%d: back to stock (config.txt %d, tryboot.txt %d)",
                    PERF_CRASH_LIMIT, pb.file.arm, pb.file.v3d, pb.file.ov, r1, r2);
        pb.have_bad = 1; pb.bad = pb.file; pb.bad_kind = 2; dirty = 1;
        if (!r1) pb.file = stock;
        pb.force_stock = 1;
    }
    if (dirty) write_state();
    clockgov_set_ov(pb.booted.ov);
    update_flags();
    return pb.is_trial;
}

void perfboot_path_changed(const char *path)
{
    if (!path) return;
    const char *a = P_JSON, *b = path;
    while (*a && *b && (*a | 32) == (*b | 32)) a++, b++;
    if (!*a && !*b) __atomic_add_fetch(&pb.json_gen, 1, __ATOMIC_RELEASE);
}

static void load_json(void)
{
    size_t n = 0;
    char *js = st_exists(P_JSON) ? st_read_file(P_JSON, 4096, &n) : 0;
    perf_cfg_from_json(js, n, &pb.cfg);
    free(js);
    pb.json_read = 1;
    push_cfg();
    sysboot_logq("perf: settings %s: %s arm_freq=%d v3d_freq=%d over_voltage=%d, governor %s, back-off %d C",
                 js ? "read" : "defaults", perf_preset_names[pb.cfg.preset], pb.cfg.ceil.arm, pb.cfg.ceil.v3d, pb.cfg.ceil.ov,
                 perf_mode_names[pb.cfg.mode], pb.cfg.back_off_c);
}

static void late(void)
{
    struct perf_boot_late_in in = { pb.is_trial, pb.trial, pb.trial_ceil, pb.file, pb.cfg.ceil, pb.have_bad, pb.bad };
    int act = perf_boot_late(&in);
    int r = 0;
    switch (act) {
    case PERF_ACT_PROVE: {
        r = set_block(P_CONFIG, P_CONFIG, &pb.trial_ceil);
        if (!r) {
            int r2 = st_exists(P_BAK) ? set_block(P_TRYBOOT, P_BAK, &pb.trial_ceil) : set_block(P_TRYBOOT, P_TRYBOOT, &pb.trial_ceil);
            if (!r2) f_unlink(P_BAK);
            f_unlink(P_TRIAL);
            pb.file = pb.trial_ceil; pb.trial = PERF_TRIAL_NONE; pb.is_trial = 0;
            if (pb.have_bad && perf_ceil_eq(&pb.bad, &pb.file)) pb.have_bad = 0;
            pb.crashes = 0;
            write_state();
            clockgov_set_flags(CLOCKGOV_F_PROVED, 0);
            sysboot_log("perf: ceilings arm_freq=%d v3d_freq=%d over_voltage=%d proved (healthy on tryboot) and written to config.txt (tryboot.txt %d)",
                        pb.file.arm, pb.file.v3d, pb.file.ov, r2);
        } else sysboot_log("perf: PROVED but writing config.txt failed (%d): the next boot is on the old ceilings", r);
        break;
    }
    case PERF_ACT_ARM:
        // tryboot.txt = config.txt with the new block (its kernel= line is
        // os/current's): the next reboot boots it once; the old tryboot.txt waits in P_BAK.
        r = st_exists(P_BAK) ? 0 : copy_file(P_TRYBOOT, P_BAK);
        if (!r) r = set_block(P_TRYBOOT, P_CONFIG, &pb.cfg.ceil);
        if (!r) { pb.trial_ceil = pb.cfg.ceil; r = write_trial("armed"); }
        if (!r) pb.trial = PERF_TRIAL_ARMED;
        else undo_trial_files();
        sysboot_log("perf: trial of arm_freq=%d v3d_freq=%d over_voltage=%d %s (%d): the next reboot tries it (tryboot)",
                    pb.cfg.ceil.arm, pb.cfg.ceil.v3d, pb.cfg.ceil.ov, r ? "NOT set up" : "set up", r);
        break;
    case PERF_ACT_DISARM:
        sysboot_log("perf: the choice changed before the reboot: trial of arm_freq=%d undone", pb.trial_ceil.arm);
        undo_trial_files();
        pb.late_done = 0;          // and the new choice next frame
        update_flags();
        return;
    case PERF_ACT_STOCK: {
        struct perf_ceil stock = perf_presets[PERF_PRESET_STOCK];
        r = set_block(P_CONFIG, P_CONFIG, &stock);
        int r2 = set_block(P_TRYBOOT, P_TRYBOOT, &stock);
        if (!r) pb.file = stock;
        sysboot_log("perf: back to stock: the block removed from config.txt (%d) and tryboot.txt (%d); applies at the next boot", r, r2);
        break;
    }
    default: break;
    }
    pb.late_done = 1;
    update_flags();
}

void perfboot_frame(int healthy, int may_write)
{
    if (!pb.ready || !sysdrive_mounted()) return;
    uint32_t g = __atomic_load_n(&pb.json_gen, __ATOMIC_ACQUIRE);
    if (g != pb.json_seen) {
        if (sysdrive_write_pending()) return;
        pb.json_seen = g;
        load_json();
        pb.late_done = 0;
        update_flags();
    }
    if (pb.nocfg || !healthy || !may_write || sysdrive_write_pending()) return;
    if (!pb.late_done) { late(); return; }
    if (!pb.clean_done && (unsigned)ms_up() >= CLEAN_MS) {
        pb.clean_done = 1;
        if (pb.crashes) { pb.crashes = 0; write_state(); sysboot_logq("perf: up 10 min: crash count cleared"); }
    }
}

void perfboot_before_restart(void)
{
    if (!pb.ready || pb.nocfg || pb.trial != PERF_TRIAL_ARMED || !sysdrive_mounted()) return;
    if (write_trial("running")) return;
    pb.trial = PERF_TRIAL_RUNNING;
    uint32_t r = sysboot_set_tryboot_flag();
    sysboot_log("perf: restarting into the trial of arm_freq=%d v3d_freq=%d over_voltage=%d (tryboot flag -> %u)",
                pb.trial_ceil.arm, pb.trial_ceil.v3d, pb.trial_ceil.ov, (unsigned)r);
}

void perfboot_cancel_trial(void)
{
    if (!pb.ready || pb.trial == PERF_TRIAL_NONE) return;
    sysboot_log("perf: an OS tryboot comes first: the overclock trial is undone (set up again after)");
    undo_trial_files();
    update_flags();
}
