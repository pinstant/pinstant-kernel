// Host tests of src/lib/perfgov.h (governor, limits, presets, perf.json,
// boot-loop protection) and the config.txt block in src/lib/bootcfg.h.
//   sh test/perf_gov_host/run.sh
#include <stdio.h>
#include <string.h>
#include "json.h"
#include "bootcfg.h"

static int fails, oks;
#define CHECK(c, ...) do { if (c) oks++; else { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- governor --------------------------------------------------------------------
static struct perf_range R = { 1200, 2000, 400, 600 };
static struct perf_gov G;
static uint32_t T;
static unsigned run(int mode, int temp_c10, uint32_t thr, int cpu, int gpu, int ms)
{
    unsigned ev = 0;
    for (int i = 0; i < ms; i += 250) {
        T += 250;
        struct perf_gov_in in = { T, temp_c10 * 100, thr, cpu, gpu };
        ev |= perf_gov_step(&G, &R, mode, 75, &in);
    }
    return ev;
}
static void reset(void) { memset(&G, 0, sizeof G); T = 1; }

static void test_governor(void)
{
    // starts at max, holds while cool
    reset();
    run(PERF_MODE_PROTECT, 500, 0, 90, 50, 2000);
    CHECK(G.arm == 2000 && G.v3d == 600 && G.state == PERF_ST_MAX, "cool start at max: %d %d %d", G.arm, G.v3d, G.state);

    // slow heat ramp: 75 C steps down 100 / 50 per half second
    unsigned ev = run(PERF_MODE_PROTECT, 755, 0, 90, 50, 500);
    CHECK(ev & PERF_EV_DOWN, "warm: a down step");
    CHECK(G.state == PERF_ST_WARM, "warm state %d", G.state);
    CHECK(G.arm == 1900 && G.v3d == 550, "one step per half second: %d %d", G.arm, G.v3d);
    run(PERF_MODE_PROTECT, 760, 0, 90, 50, 5000);
    CHECK(G.arm == 1200 && G.v3d == 400, "stays warm: down to the minimum, never below: %d %d", G.arm, G.v3d);

    // between 70 and 75: hold
    run(PERF_MODE_PROTECT, 720, 0, 90, 50, 10000);
    CHECK(G.arm == 1200 && G.state == PERF_ST_RECOVER, "hold between: %d state %d", G.arm, G.state);

    // cool: up one step a second after 3 s calm
    run(PERF_MODE_PROTECT, 650, 0, 90, 50, 2750);
    CHECK(G.arm == 1200, "not before 3 s calm: %d", G.arm);
    run(PERF_MODE_PROTECT, 650, 0, 90, 50, 250);
    CHECK(G.arm == 1300 && G.v3d == 450, "first step up at 3 s: %d %d", G.arm, G.v3d);
    run(PERF_MODE_PROTECT, 650, 0, 90, 50, 1000);
    CHECK(G.arm == 1400, "one step per second: %d", G.arm);
    run(PERF_MODE_PROTECT, 650, 0, 90, 50, 20000);
    CHECK(G.arm == 2000 && G.v3d == 600 && G.state == PERF_ST_MAX, "back to max: %d %d", G.arm, G.v3d);

    // a spike to 82: straight to the minimum
    ev = run(PERF_MODE_PROTECT, 820, 0, 90, 50, 250);
    CHECK(G.arm == 1200 && G.v3d == 400 && G.state == PERF_ST_HOT && (ev & PERF_EV_DOWN), "hot: %d %d %d", G.arm, G.v3d, G.state);

    // 74 / 76 oscillation: steps down while >= 75, never back up (no flip-flop)
    reset();
    run(PERF_MODE_PROTECT, 500, 0, 90, 50, 1000);
    int ups = 0, last = G.arm;
    for (int i = 0; i < 40; i++) {
        run(PERF_MODE_PROTECT, i & 1 ? 760 : 740, 0, 90, 50, 250);
        if (G.arm > last) ups++;
        last = G.arm;
    }
    CHECK(ups == 0, "74/76: no step up while it hovers (%d ups)", ups);

    // under-voltage / firmware throttle: protect at once, recover once clear for 3 s
    reset();
    run(PERF_MODE_PROTECT, 500, 0, 90, 50, 1000);
    ev = run(PERF_MODE_PROTECT, 500, 0x1, 90, 50, 250);
    CHECK(G.arm == 1200 && G.state == PERF_ST_PROTECT && (ev & PERF_EV_FW), "under-voltage: protect %d %d", G.arm, G.state);
    run(PERF_MODE_PROTECT, 500, 0x50000, 90, 50, 2500);   // sticky bits only
    CHECK(G.arm == 1200, "sticky bits don't count, 3 s not yet: %d", G.arm);
    run(PERF_MODE_PROTECT, 500, 0x50000, 90, 50, 1000);
    CHECK(G.arm > 1200, "recovering after the bit cleared: %d", G.arm);
    run(PERF_MODE_PROTECT, 500, 0x8, 90, 50, 250);
    CHECK(G.state == PERF_ST_PROTECT, "soft temp limit bit protects too");

    // Off: always max, whatever the temperature
    reset();
    run(PERF_MODE_OFF, 900, 0x4, 0, 0, 2000);
    CHECK(G.arm == 2000 && G.v3d == 600 && G.state == PERF_ST_OFF, "off: max %d %d", G.arm, G.v3d);

    // Optimal: quiet for 3 s -> minimum; load -> max at once
    reset();
    run(PERF_MODE_OPTIMAL, 500, 0, 10, 2, 2750);
    CHECK(G.arm == 2000, "optimal: not before 3 s quiet: %d", G.arm);
    ev = run(PERF_MODE_OPTIMAL, 500, 0, 10, 2, 500);
    CHECK(G.arm == 1200 && G.v3d == 400 && G.state == PERF_ST_IDLE && (ev & PERF_EV_IDLE), "optimal idle: %d %d %d", G.arm, G.v3d, G.state);
    // at the minimum, work that still fits (70 % < 85 %) holds it there
    run(PERF_MODE_OPTIMAL, 500, 0, 70, 60, 2000);
    CHECK(G.arm == 1200 && G.v3d == 400, "optimal: fitting load holds the minimum: %d %d", G.arm, G.v3d);
    // CPU busy -> its clock to the top in one tick; the GPU's stays (each on its own)
    ev = run(PERF_MODE_OPTIMAL, 500, 0, 90, 20, 250);
    CHECK(G.arm == 2000 && G.v3d == 400 && (ev & PERF_EV_LOAD), "optimal: CPU load -> CPU max in one tick: %d %d", G.arm, G.v3d);
    ev = run(PERF_MODE_OPTIMAL, 500, 0, 50, 90, 250);
    CHECK(G.v3d == 600 && (ev & PERF_EV_LOAD), "optimal: GPU load -> GPU max in one tick: %d", G.v3d);
    // in between at the top (50 % at 2000 would be 83 % at 1200): holds
    run(PERF_MODE_OPTIMAL, 500, 0, 50, 50, 10000);
    CHECK(G.arm == 2000 && G.v3d == 600, "optimal: moderate load holds max: %d %d", G.arm, G.v3d);
    // the idle dashboard: CPU ~21 %, GPU ~40 % at 600 (= 60 % at 400): both drop, and stay
    run(PERF_MODE_OPTIMAL, 500, 0, 21, 40, 3500);
    CHECK(G.arm == 1200 && G.v3d == 400, "optimal: dashboard-like load drops both: %d %d", G.arm, G.v3d);
    run(PERF_MODE_OPTIMAL, 500, 0, 35, 60, 10000);
    CHECK(G.arm == 1200 && G.v3d == 400, "optimal: no flapping at the minimum: %d %d", G.arm, G.v3d);
    // the quiet timer restarts on load
    run(PERF_MODE_OPTIMAL, 500, 0, 90, 90, 250);
    run(PERF_MODE_OPTIMAL, 500, 0, 10, 2, 2000);
    run(PERF_MODE_OPTIMAL, 500, 0, 60, 2, 250);
    run(PERF_MODE_OPTIMAL, 500, 0, 10, 2, 2000);
    CHECK(G.arm == 2000, "optimal: the quiet timer restarts on load: %d", G.arm);
    // optimal + hot: the thermal cap wins over load
    run(PERF_MODE_OPTIMAL, 830, 0, 90, 90, 250);
    CHECK(G.arm == 1200 && G.state == PERF_ST_HOT, "optimal hot: %d %d", G.arm, G.state);
    // unknown load: behaves like Protection
    reset();
    run(PERF_MODE_OPTIMAL, 500, 0, -1, -1, 10000);
    CHECK(G.arm == 2000, "optimal without a load signal stays at max: %d", G.arm);

    // range change while running: clocks follow into the new range
    reset();
    run(PERF_MODE_PROTECT, 500, 0, 90, 50, 1000);
    struct perf_range r2 = { 1000, 1500, 300, 450 };
    struct perf_gov_in in = { T += 250, 50000, 0, 90, 50 };
    perf_gov_step(&G, &r2, PERF_MODE_PROTECT, 75, &in);
    CHECK(G.arm == 1500 && G.v3d == 450, "range clamp: %d %d", G.arm, G.v3d);
}

// ---- limits, presets, perf.json ---------------------------------------------------
static void test_cfg(void)
{
    struct perf_ceil c = { 2500, 900, 9 };
    perf_ceil_clamp(&c);
    CHECK(c.arm == 2147 && c.v3d == 750 && c.ov == 6, "hard limits %d %d %d", c.arm, c.v3d, c.ov);
    c = (struct perf_ceil){ 1000, 100, -3 };
    CHECK(perf_ceil_clamp(&c) && perf_ceil_is_stock(&c), "below stock -> stock");
    c = (struct perf_ceil){ 2010, 612, 3 };
    perf_ceil_clamp(&c);
    CHECK(c.arm == 2000 && c.v3d == 600, "25 MHz steps %d %d", c.arm, c.v3d);

    struct perf_cfg g;
    const char *j = "{\"preset\":\"mild\",\"arm_freq\":2147,\"governor\":\"optimal\",\"back_off_c\":99}";
    perf_cfg_from_json(j, strlen(j), &g);
    CHECK(g.ceil.arm == 2000 && g.ceil.v3d == 600 && g.ceil.ov == 6, "mild preset wins over numbers %d", g.ceil.arm);
    CHECK(g.mode == PERF_MODE_OPTIMAL && g.back_off_c == 80, "mode + back-off clamp %d %d", g.mode, g.back_off_c);
    j = "{\"preset\":\"high\"}";
    perf_cfg_from_json(j, strlen(j), &g);
    CHECK(g.ceil.arm == 2100 && g.ceil.v3d == 700 && g.ceil.ov == 6 && g.mode == PERF_MODE_PROTECT, "high + default protection");
    j = "{\"preset\":\"custom\",\"arm_freq\":3000,\"v3d_freq\":800,\"over_voltage\":8,\"force_turbo\":1}";
    perf_cfg_from_json(j, strlen(j), &g);
    CHECK(g.ceil.arm == 2147 && g.ceil.v3d == 750 && g.ceil.ov == 6, "custom clamped %d %d %d", g.ceil.arm, g.ceil.v3d, g.ceil.ov);
    perf_cfg_from_json("nonsense", 8, &g);
    CHECK(g.preset == PERF_PRESET_STOCK && g.mode == PERF_MODE_PROTECT, "bad file -> defaults (stock, protection)");
    perf_cfg_from_json(0, 0, &g);
    CHECK(g.arm_min == 1200 && g.v3d_min == 400 && g.back_off_c == 75, "no file -> defaults");

    struct perf_range r;
    j = "{\"preset\":\"mild\",\"arm_min\":100,\"arm_max\":1900}";
    perf_cfg_from_json(j, strlen(j), &g);
    perf_range_from(&r, &g, 600, 2000, 250, 600);
    CHECK(r.arm_lo == 600 && r.arm_hi == 1900 && r.v3d_lo == 400 && r.v3d_hi == 600, "range %d..%d %d..%d", r.arm_lo, r.arm_hi, r.v3d_lo, r.v3d_hi);
    perf_cfg_defaults(&g);
    g.arm_max = 2100; perf_cfg_clamp(&g);
    perf_range_from(&r, &g, 600, 1800, 250, 500);
    CHECK(r.arm_hi == 1800 && r.v3d_hi == 500, "range never above the firmware ceiling %d %d", r.arm_hi, r.v3d_hi);
}

// ---- config.txt block ----------------------------------------------------------
static const char *set(const char *in, struct perf_ceil c, size_t *outn)
{
    static char out[4096];
    size_t m = bootcfg_set_perf(in, strlen(in), &c, out, sizeof out);
    *outn = m;
    if (m) out[m] = 0;
    return m ? out : 0;
}

static void test_bootcfg(void)
{
    const char *base = "arm_64bit=1\nkernel=os/current/kernel8.img\n[pi4]\nhdmi_group=1\n";
    size_t n;
    struct perf_ceil mild = perf_presets[PERF_PRESET_MILD], stock = perf_presets[PERF_PRESET_STOCK];
    CHECK(!set(base, stock, &n), "stock on a stock file: nothing to do");
    const char *a = set(base, mild, &n);
    CHECK(a && !strncmp(a, base, strlen(base)), "the old lines stay first, byte for byte");
    const char *want = "arm_64bit=1\nkernel=os/current/kernel8.img\n[pi4]\nhdmi_group=1\n"
                       BOOTCFG_PERF_BEGIN "\n[all]\narm_freq=2000\nv3d_freq=600\nover_voltage=6\n[all]\n" BOOTCFG_PERF_END "\n";
    CHECK(a && !strcmp(a, want), "mild block appended:\n%s", a ? a : "(null)");
    char copy[4096];
    snprintf(copy, sizeof copy, "%s", a);
    CHECK(!set(copy, mild, &n), "idempotent: the same block again changes nothing");
    struct perf_ceil got;
    CHECK(bootcfg_get_perf(copy, strlen(copy), &got) && perf_ceil_eq(&got, &mild), "read back %d %d %d", got.arm, got.v3d, got.ov);
    // replace in place, with lines after the block kept
    char mid[8192];
    snprintf(mid, sizeof mid, "%sdisable_splash=1\n", copy);
    const char *b = set(mid, perf_presets[PERF_PRESET_HIGH], &n);
    CHECK(b && strstr(b, "arm_freq=2100\nv3d_freq=700\n") && strstr(b, BOOTCFG_PERF_END "\ndisable_splash=1\n") && !strstr(b, "arm_freq=2000"),
          "replaced in place:\n%s", b ? b : "(null)");
    // back to stock: exactly the original bytes
    const char *s = set(copy, stock, &n);
    CHECK(s && !strcmp(s, base), "stock removes the block: the original file again");
    // CRLF, no final newline
    const char *crlf = "arm_64bit=1\r\nkernel=os/current/kernel8.img";
    const char *c2 = set(crlf, mild, &n);
    CHECK(c2 && strstr(c2, "kernel8.img\r\n" BOOTCFG_PERF_BEGIN "\r\n[all]\r\narm_freq=2000\r\n"), "CRLF kept:\n%s", c2 ? c2 : "(null)");
    // limits enforced inside the writer too
    const char *l = set(base, (struct perf_ceil){ 9999, 9999, 99 }, &n);
    CHECK(l && strstr(l, "arm_freq=2147\nv3d_freq=750\nover_voltage=6\n"), "writer clamps");
    CHECK(l && !strstr(l, "force_turbo"), "never force_turbo");
    // a begin with no end is left alone (not ours to guess): appended block after it
    const char *broken = "a=1\n" BOOTCFG_PERF_BEGIN "\narm_freq=2000\n";
    CHECK(!bootcfg_get_perf(broken, strlen(broken), &got) && got.arm == 1800, "half a block reads as stock");
    // out too small
    char tiny[16];
    CHECK(bootcfg_set_perf(base, strlen(base), &mild, tiny, sizeof tiny) == 0, "too small: left alone");
}

// ---- boot-loop protection ----------------------------------------------------------
static void test_boot(void)
{
    struct perf_ceil mild = perf_presets[PERF_PRESET_MILD], high = perf_presets[PERF_PRESET_HIGH], stock = perf_presets[0];
    struct perf_boot_early_in e = { 0 };
    struct perf_boot_early_out o;
    e.running = stock;
    // armed, then a tryboot: the trial runs
    e.tryboot = 1; e.trial = PERF_TRIAL_RUNNING; e.trial_ceil = mild;
    perf_boot_early(&e, &o);
    CHECK(o.is_trial && !o.trial_failed && !o.revert, "tryboot with a running trial = the trial");
    // the trial hung: the firmware's one-shot tryboot means config.txt next
    e.tryboot = 0;
    perf_boot_early(&e, &o);
    CHECK(!o.is_trial && o.trial_failed, "normal boot after a running trial = failed");
    // an OS update's tryboot without a perf trial: nothing to do with us
    e.tryboot = 1; e.trial = PERF_TRIAL_NONE;
    perf_boot_early(&e, &o);
    CHECK(!o.is_trial && !o.trial_failed, "OS tryboot: not a perf trial");
    // crash guard
    e = (struct perf_boot_early_in){ 0 };
    e.running = high; e.prev_known = 1; e.prev_bad = 1; e.crashes = 0;
    perf_boot_early(&e, &o);
    CHECK(o.crashes == 1 && !o.revert, "one crash: counted");
    e.crashes = 1;
    perf_boot_early(&e, &o);
    CHECK(o.revert && o.crashes == 0, "two crashes in a row: back to stock");
    e.prev_bad = 0;
    perf_boot_early(&e, &o);
    CHECK(o.crashes == 0 && !o.revert, "a clean boot clears the count");
    e.prev_known = 0; e.prev_bad = 1; e.crashes = 1;
    perf_boot_early(&e, &o);
    CHECK(o.crashes == 1 && !o.revert, "a cold power-up neither counts nor clears");
    e.running = stock; e.prev_known = 1; e.crashes = 1;
    perf_boot_early(&e, &o);
    CHECK(!o.revert, "stock never reverts");

    struct perf_boot_late_in l = { 0 };
    l.running = stock; l.wanted = mild;
    CHECK(perf_boot_late(&l) == PERF_ACT_ARM, "new ceilings: arm a trial");
    l.trial = PERF_TRIAL_ARMED; l.trial_ceil = mild;
    CHECK(perf_boot_late(&l) == PERF_ACT_NONE, "armed: wait for the reboot");
    l.wanted = high;
    CHECK(perf_boot_late(&l) == PERF_ACT_DISARM, "armed but changed: disarm (then re-arm)");
    l.trial = PERF_TRIAL_NONE;
    l.is_trial = 1;
    CHECK(perf_boot_late(&l) == PERF_ACT_PROVE, "trial boot healthy: prove");
    l.is_trial = 0; l.running = mild; l.wanted = mild;
    CHECK(perf_boot_late(&l) == PERF_ACT_NONE, "running what is wanted: nothing");
    l.wanted = stock;
    CHECK(perf_boot_late(&l) == PERF_ACT_STOCK, "stock goes straight in (no trial)");
    l.running = stock; l.wanted = high; l.have_bad = 1; l.bad = high;
    CHECK(perf_boot_late(&l) == PERF_ACT_NONE, "failed ceilings are not tried again");
    l.wanted = mild;
    CHECK(perf_boot_late(&l) == PERF_ACT_ARM, "a different choice is tried");
}

int main(void)
{
    test_governor();
    test_cfg();
    test_bootcfg();
    test_boot();
    printf("%d ok, %d failed\n", oks, fails);
    return fails != 0;
}
