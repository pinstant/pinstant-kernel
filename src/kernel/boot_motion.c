/* Procedural boot animation on a monotonic, boot-only timeline.
 * GPL-2.0-or-later. Foreground-only state: core0/IRQs must never render or
 * enter the gate. Each 60 fps frame is a pure function of its index
 * (boot_anim.c), so late ticks skip directly to the current frame, never
 * extend the clip or render an unbounded backlog.
 */
#include "boot_motion.h"
#include "boot_anim.h"
#include "fb.h"
#include "logo.h"
#ifndef BOOT_MOTION_HOST
#include "kernel.h"
#include "spin.h"
#include "smp.h"
#endif
#if USE_AUDIO
#include "boot_audio.h"
#endif
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "dbg.h"
#ifndef BOOT_MOTION_HOST
#include "sysboot.h"
#else
void sysboot_mark_at(const char *what, uint64_t ticks);
#endif

// CPU-only scratch (boot_anim's ~4 MB) is needed for just this boot; keep it
// off the fixed below-288MiB image budget.
static int pixels;
static uint64_t started_at, last_paint;
static unsigned frame, alpha, paints, skipped, rendered_frames, max_render_ms;
/* The animation runs on ANIM_CORE (core 2, the game worker core, idle
 * until the first game or app worker) with its own clock and its own
 * flips, from the first frame after start until the app's first frame:
 * the 3 s timeline, then the idle loop that keeps the final scene moving,
 * then a 300 ms fade-out in motion. It splits its heavy phases onto core 3
 * until the dashboard claims that core. The foreground (core 1: SD reads,
 * loading the dashboard) never paints and its SD reads run at full size.
 *
 * Anything that later needs core 2 or 3 for good (app worker schedulers,
 * the foreground's hop to core 3) first calls boot_motion_yield_core(),
 * which stops our use of it within one frame. If core 2 is unavailable or
 * yielded, the foreground falls back to the OS 7 behaviour: it paints the
 * timeline at SD safe points and then holds the final frame (no motion)
 * until the hand-over fade, which it draws itself inside the gate. */
#define FADE_MS 300u
#define IDLE_CAP_MS 600000u            /* 10 min: frame index stays small */
#define ANIM_CORE 2u
static uint64_t exit_ms;               /* timeline ms the fade-out started (0 = not yet); atomic */
static unsigned fade, idle_paints, idle_gap_ms;
static uint32_t faded, anim_on, anim_stop, anim_used;   /* atomic: shared with the anim core */
static uint32_t yielded[4];            /* cores we may no longer post to */
static int end_logged;
static unsigned display_owned;
static int prepared, started, released, drawing, waiting, done, cue;
static long drawn = -1;                /* frame * 512 + fade of the internal buffer */
static uint64_t now_ms(void)
{
#ifdef BOOT_MOTION_HOST
    return boot_motion_host_ms();
#else
    uint64_t t = read_cntpct(), f = read_cntfrq();
    return t / f * 1000 + t % f * 1000 / f;
#endif
}
static int foreground(void)
{
#ifndef BOOT_MOTION_HOST
    if (spin_live && !smp_on_fg_core()) return 0;
#endif
    return 1;
}
static void stop_cue(void)
{
#if USE_AUDIO
    if (cue) audio_boot_cue_stop();
#endif
    cue = 0;
}
static void report(const char *event, uint64_t elapsed, int ready)
{
    char line[112];
    if (event[0] == 's')
        snprintf(line, sizeof line, "boot-motion start ready=%d cue=%d", ready, cue);
    else if (event[0] == 'c')
        snprintf(line, sizeof line, "boot-motion end ms=%llu paint=%u render=%u skip=%u max=%ums",
            (unsigned long long)elapsed, paints, rendered_frames, skipped, max_render_ms);
    else if (event[0] == 'a')
        snprintf(line, sizeof line, "boot-motion app-release ms=%llu anim=%s idle-paint=%u idle-gap=%ums max=%ums",
            (unsigned long long)elapsed, anim_used ? (__atomic_load_n(&yielded[ANIM_CORE], __ATOMIC_ACQUIRE) ? "core2-yielded" : "core2") : "fg",
            idle_paints, idle_gap_ms, max_render_ms);
    else
        snprintf(line, sizeof line, "boot-motion %s ms=%llu", event, (unsigned long long)elapsed);
    dbg_log(line);
    /* Timeline marks are RAM-only; the shell persists them later. Never
     * perform filesystem writes from the SD renderer safe point. */
    sysboot_mark_at(event[0] == 's' ? "motion-start" : event[0] == 'c' ? "motion-end" :
        event[0] == 'a' ? "motion-app" : "motion-recovery", 0);
}
static void report_end(uint64_t elapsed)
{
    if (done && !end_logged) { end_logged = 1; report("complete", elapsed, 0); }
}
/* The heavy phases (ribbon rows, screen bands, the 2x blit) are split
 * over the cores we may use: never core 0, never the core running the
 * foreground thread, never one yielded. The renderer's core does part 0;
 * a part whose post fails runs here instead. Helpers touch only boot_anim's
 * buffers and the back buffer. A helper that misses a 100 ms deadline
 * retires the helpers for the rest of the clip and keeps the scratch from
 * being freed under it. */
#define PARTS_MAX 3u
enum { PH_POLAR, PH_BAND, PH_BLIT };
static unsigned ph_kind, ph_parts = 1;
static void ph_run(unsigned part)
{
    if (ph_kind == PH_POLAR) boot_anim_polar(part, ph_parts);
    else if (ph_kind == PH_BAND) boot_anim_band(part, ph_parts);
    else boot_anim_blit_part(fb, width, height, pitch, part, ph_parts);
}
static uint32_t helper_busy[PARTS_MAX], helper_core[PARTS_MAX];
static int helpers_stuck;
static void helper1(void) { ph_run(1); __atomic_store_n(&helper_busy[1], 0, __ATOMIC_RELEASE); }
static void helper2(void) { ph_run(2); __atomic_store_n(&helper_busy[2], 0, __ATOMIC_RELEASE); }
static int helpers_idle(void)
{
    return !__atomic_load_n(&helper_busy[1], __ATOMIC_ACQUIRE) && !__atomic_load_n(&helper_busy[2], __ATOMIC_ACQUIRE);
}
static int run_on(uint32_t core, void (*fn)(void))
{
    if (core == 0 || core >= 4 || __atomic_load_n(&yielded[core], __ATOMIC_ACQUIRE)) return -1;
#ifdef BOOT_MOTION_HOST
    return boot_motion_host_run_on(core, fn);
#elif USE_SMP
    if (!spin_live || smp_core_id() == core || spin_fg_core == core) return -1;
    return smp_run_on(core, fn);
#else
    (void)fn;
    return -1;
#endif
}
static void phase(unsigned kind)
{
    ph_kind = kind;
    uint32_t cand[PARTS_MAX - 1];
    unsigned n = 0;
#if !defined(BOOT_MOTION_HOST) && USE_SMP
    if (spin_live && !helpers_stuck) {
        uint32_t me = smp_core_id();
        for (uint32_t c = 1; c < SMP_CORES && n < PARTS_MAX - 1; c++)
            if (c != me && c != spin_fg_core && !__atomic_load_n(&yielded[c], __ATOMIC_ACQUIRE)) cand[n++] = c;
    }
#endif
    ph_parts = 1 + n;
    int posted[PARTS_MAX] = {0};
    for (unsigned p = 1; p <= n; p++) {
        helper_core[p] = cand[p - 1];
        __atomic_store_n(&helper_busy[p], 1, __ATOMIC_RELEASE);
        if (run_on(cand[p - 1], p == 1 ? helper1 : helper2) == 0) posted[p] = 1;
        else __atomic_store_n(&helper_busy[p], 0, __ATOMIC_RELEASE);
    }
    for (unsigned p = 0; p < ph_parts; p++) if (!posted[p]) ph_run(p);
    uint64_t deadline = now_ms() + 100;
    for (unsigned p = 1; p < ph_parts; p++)
        while (posted[p] && __atomic_load_n(&helper_busy[p], __ATOMIC_ACQUIRE))
            if (now_ms() > deadline) { helpers_stuck = 1; break; }
}
static int render(void)
{
    if (!pixels || !fb || !width || !height || pitch < width * 4u) return 0;
    long key = (long)frame * 512 + (long)fade;
    if (drawn != key) {
        boot_anim_prepare(frame);
        phase(PH_POLAR);
        phase(PH_BAND);
        boot_anim_overlay();
        if (fade) boot_anim_fade(256 - fade);
        drawn = key;
        rendered_frames++;
    }
    int x0, y0, w, h;
    boot_anim_fit(width, height, &x0, &y0, &w, &h);
    if (!w || !h) return 0;
    phase(PH_BLIT);
    logo_motion_lockup(x0, y0, w, h, (int)(alpha * (256 - fade) / 256));
    paints++;
    return 1;
}
/* Frame, wordmark alpha and fade for a timeline time. */
static void timeline_state(uint64_t elapsed, unsigned *next, unsigned *a, unsigned *f)
{
    if (elapsed > IDLE_CAP_MS) elapsed = IDLE_CAP_MS;
    *next = (unsigned)(elapsed * BOOT_ANIM_FPS / 1000);
    // The wordmark fades in over the last second on the same frame grid.
    unsigned fms = *next * 1000 / BOOT_ANIM_FPS;
    *a = fms <= 2000 ? 0 : fms >= 3000 ? 1000 : fms - 2000;
    uint64_t ex = __atomic_load_n(&exit_ms, __ATOMIC_ACQUIRE);
    *f = 0;
    if (ex) *f = fms <= ex ? 0 : fms - ex >= FADE_MS ? 256 : (unsigned)((fms - ex) * 256 / FADE_MS);
}
/* The anim core's job: its own clock, its own flips, until the hand-over
 * fade has shown its dark frame, a release, or a yield of its core. */
static void anim_job(void)
{
    while (!__atomic_load_n(&anim_stop, __ATOMIC_ACQUIRE) && !__atomic_load_n(&yielded[ANIM_CORE], __ATOMIC_ACQUIRE)) {
        uint64_t now = now_ms(), elapsed = now >= started_at ? now - started_at : 0;
        unsigned next, a, f;
        timeline_state(elapsed, &next, &a, &f);
        if (next == frame && a == alpha && f == fade) {
#ifndef BOOT_MOTION_HOST
            __asm__ volatile("yield");
#endif
            continue;
        }
        if (next > frame + 1 && frame < BOOT_ANIM_FRAMES) skipped += next - frame - 1;
        if (frame >= BOOT_ANIM_FRAMES) {
            unsigned gap = (unsigned)(now - last_paint);
            if (gap > idle_gap_ms) idle_gap_ms = gap;
            idle_paints++;
        }
        frame = next; alpha = a; fade = f; last_paint = now;
        fb_begin_frame();
        uint64_t begin = now_ms();
        int ok = render();
        uint64_t cost = now_ms() - begin;
        if (cost > max_render_ms) max_render_ms = (unsigned)cost;
        /* never flip after a release or a yield */
        if (__atomic_load_n(&anim_stop, __ATOMIC_ACQUIRE) || __atomic_load_n(&yielded[ANIM_CORE], __ATOMIC_ACQUIRE)) break;
        if (ok) fb_present();
        if (f == 256) { __atomic_store_n(&faded, 1, __ATOMIC_RELEASE); break; }
    }
    __atomic_store_n(&anim_on, 0, __ATOMIC_RELEASE);
}
void boot_motion_prepare(void)
{
    if (prepared || released) return;
    prepared = 1;
    __atomic_store_n(&display_owned, 1, __ATOMIC_RELEASE);
    // Frame zero is near-white. Keep pre-audio/USB setup dark rather than
    // holding the white flash for an arbitrary hardware initialization time.
    if (fb && width && height && pitch>=width*4u)
        for (unsigned y=0;y<height;y++) memset(fb+(size_t)y*pitch,0,(size_t)width*4);
}
void boot_motion_start(void)
{
    if (started || released || !foreground()) return;
    boot_motion_prepare();
    started = 1;
    if (fb && width && height && pitch>=width*4u) {
        pixels = boot_anim_init() == 0;
        if (!pixels) dbg_log("boot-motion: frame scratch unavailable; staying dark");
        else {
            drawing=1;fb_begin_frame();uint64_t begin=now_ms();int ok=render();
            max_render_ms=(unsigned)(now_ms()-begin);
            if(ok)fb_present();
            drawing=0;
        }
    }
    started_at = now_ms();
    last_paint = started_at;
    int ready = 0;
#if USE_AUDIO
    ready = audio_boot_cue_ready();
    cue = drawn == 0 && ready && audio_boot_cue_start() == 0;
#endif
    report("start", 0, ready);
    /* No hardware/audio wait: missing HDMI or failed cue stays silent. */
    if (pixels && fb && width && height && pitch >= width * 4u) {
        __atomic_store_n(&anim_on, 1, __ATOMIC_RELEASE);
        if (run_on(ANIM_CORE, anim_job) == 0) anim_used = 1;
        else {
            __atomic_store_n(&anim_on, 0, __ATOMIC_RELEASE);
            dbg_log("boot-motion: core 2 busy; painting at SD safe points until it is free");
        }
    }
}
int boot_motion_owns_display(void) { return __atomic_load_n(&display_owned, __ATOMIC_ACQUIRE) != 0; }
int boot_motion_pending(void) { return started && !released; }
int boot_motion_io_active(void)
{
    /* Only while the foreground itself paints the timeline (fallback). */
    return started && !released && !done && !__atomic_load_n(&anim_on, __ATOMIC_ACQUIRE) &&
        foreground() && pixels && fb && width && height;
}
void boot_motion_poll(void)
{
    if (!started || released || drawing || !foreground()) return;
    uint64_t now = now_ms(), elapsed = now >= started_at ? now - started_at : 0;
    if (elapsed >= BOOT_ANIM_MS && !done) { done = 1; stop_cue(); }
    if (__atomic_load_n(&anim_on, __ATOMIC_ACQUIRE)) { report_end(elapsed); return; }   /* core 2 paints */
    /* Core 2 may have been busy at start (the SMP self-test): keep offering
     * it the clip until it takes it or the timeline is over. */
    if (!anim_used && !done && pixels && fb && width && height && pitch >= width * 4u) {
        __atomic_store_n(&anim_on, 1, __ATOMIC_RELEASE);
        if (run_on(ANIM_CORE, anim_job) == 0) { anim_used = 1; report_end(elapsed); return; }
        __atomic_store_n(&anim_on, 0, __ATOMIC_RELEASE);
    }
    unsigned next, a, f;
    timeline_state(elapsed, &next, &a, &f);
    /* Outside the hand-over fade the foreground never paints past the end. */
    if (!__atomic_load_n(&exit_ms, __ATOMIC_ACQUIRE) && next > BOOT_ANIM_FRAMES) {
        next = frame > BOOT_ANIM_FRAMES ? frame : BOOT_ANIM_FRAMES;   /* hold what core 2 last showed */
        a = 1000; f = 0;
    }
    if (next == frame && a == alpha && f == fade) { report_end(elapsed); return; }
    if (!done && next > frame + 1) skipped += next - frame - 1;
    frame = next; alpha = a; fade = f; last_paint = now;
    if (!pixels || !fb || !width || !height || pitch < width * 4u) {
        if (f == 256) __atomic_store_n(&faded, 1, __ATOMIC_RELEASE);
        report_end(elapsed); return;
    }
    drawing = 1;
    uint64_t begin = now_ms();
    fb_begin_frame(); int ok=render();
    uint64_t cost = now_ms() - begin;
    if (cost > max_render_ms) max_render_ms = cost > 0xffffffffu ? 0xffffffffu : (unsigned)cost;
    if(ok)fb_present();
    if (f == 256) __atomic_store_n(&faded, 1, __ATOMIC_RELEASE);
    drawing = 0;
    report_end(elapsed);
}
/* Wait (bounded) until nothing of ours runs on core c. */
static void wait_core_free(uint32_t c)
{
    uint64_t deadline = now_ms() + 100;   /* one frame is well under this */
    for (;;) {
        int busy = c == ANIM_CORE && __atomic_load_n(&anim_on, __ATOMIC_ACQUIRE);
        for (unsigned p = 1; p < PARTS_MAX; p++)
            if (helper_core[p] == c && __atomic_load_n(&helper_busy[p], __ATOMIC_ACQUIRE)) busy = 1;
        if (!busy || now_ms() >= deadline) return;
    }
}
void boot_motion_yield_core(unsigned core)
{
    if (core == 0 || core >= 4 || __atomic_load_n(&yielded[core], __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&yielded[core], 1, __ATOMIC_RELEASE);
    if (!started) return;
    wait_core_free(core);
    if (core == ANIM_CORE && !released) dbg_log("boot-motion: core 2 claimed; foreground holds the frame");
}
static void release(const char *reason)
{
    if (released) return;
    released = 1; /* before audio cleanup or any possible nested callback */
    __atomic_store_n(&anim_stop, 1, __ATOMIC_RELEASE);
    wait_core_free(ANIM_CORE);   /* before giving the display away: no flip after this */
    __atomic_store_n(&display_owned, 0, __ATOMIC_RELEASE);
    stop_cue();
    if (helpers_idle() && !__atomic_load_n(&anim_on, __ATOMIC_ACQUIRE)) boot_anim_free();
    else dbg_log("boot-motion: helper still running; scratch kept");   /* never freed under it */
    pixels=0;
    uint64_t now = now_ms();
    report(reason, started && now >= started_at ? now - started_at : 0, 0);
}
void boot_motion_release_app(void) { release("app-release"); }
void boot_motion_cancel(void) { release("recovery-cancel"); }
int boot_motion_before_app(void (*service)(void *), void *ctx)
{
    if (released || !started) return 1;
    if (waiting || drawing || !foreground()) return 0;
    waiting = 1;
    /* The 3 s timeline always plays to its end, then the scene fades out
     * over FADE_MS while still moving (on core 2 if it runs, else here);
     * the app flips after the dark frame. */
    while (!__atomic_load_n(&faded, __ATOMIC_ACQUIRE) && !released) {
        if (done && !__atomic_load_n(&exit_ms, __ATOMIC_ACQUIRE)) {
            uint64_t now = now_ms(), ex = now > started_at ? now - started_at : 1;
            __atomic_store_n(&exit_ms, ex < BOOT_ANIM_MS ? BOOT_ANIM_MS : ex, __ATOMIC_RELEASE);
        }
        boot_motion_poll();
        uint64_t ex = __atomic_load_n(&exit_ms, __ATOMIC_ACQUIRE);
        if (ex && now_ms() - started_at > ex + FADE_MS + 500)
            __atomic_store_n(&faded, 1, __ATOMIC_RELEASE); /* never stall the app */
        if (service) service(ctx);
    }
    waiting = 0;
    return 1;
}
#ifdef BOOT_MOTION_HOST
unsigned boot_motion_test_frame(void) { return frame; }
unsigned boot_motion_test_alpha(void) { return alpha; }
int boot_motion_test_done(void) { return done; }
unsigned boot_motion_test_fade(void) { return fade; }
int boot_motion_test_anim(void) { return (int)__atomic_load_n(&anim_on, __ATOMIC_ACQUIRE); }
unsigned boot_motion_test_idle_paints(void) { return idle_paints; }
#endif
