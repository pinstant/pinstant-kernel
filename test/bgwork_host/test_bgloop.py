#!/usr/bin/env python3
"""Stage 6: background programs' loops on core 2, in the worker run queue.

A discrete-time simulation of core 2: the production scheduler choice
(pick/klass/may_run from appthreads_platform.c) and the production loop
(bg_loop from bgsched.c) run as ucontext contexts on a virtual clock. The
front program's workers keep core 2 saturated; four background programs run
at once, one of them a music player whose stream drains in real time.
Checks: every program ticks on its period, the player is never starved
(deadline boost) and gets more often after an underrun, the others are only
slowed by ageing, budget overruns park a runaway, nothing starves the
front's workers."""
from common import body, ROOT, run
P = 'src/kernel/appthreads_platform.c'; B = 'src/kernel/bgsched.c'
src = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ucontext.h>
#include "bgsched.h"
#define PIN_THREAD_MAX_WORKERS 16u
#define APPTHREADS_CONTEXTS 24u
#define PROG_RUNNING 1
#define PIN_E_INVAL -22
struct prog { int slot, state; char id[16]; };
struct native_worker {
    struct prog *owner; uint32_t ready, blocked, claimed, bg, bg_class, stop;
    uint64_t wait_start, wait_timeout, last_run;
} native_workers[APPTHREADS_CONTEXTS];
static struct { unsigned current; } schedulers[2];
static uint64_t vnow;                                          // virtual microseconds
static uint64_t read_cntfrq(void) { return 1000000; }        // 1 tick = 1 us
static uint64_t read_cntpct(void) { return vnow; }
static uint64_t appthreads_clock(void) { return vnow; }
static uint64_t us_now(void) { return vnow; }
static int front_slot = 0;
static int loader_front(void *x) { (void)x; return front_slot; }
static int liverun_is(const struct prog *p) { (void)p; return 0; }
static uint32_t appthreads_worker_cores(const struct prog *p) { (void)p; return 1; }
static void st_log(const char *f, ...) { (void)f; }
'''
src += body(P, 'static unsigned klass(') + '\n' + body(P, 'static int may_run(') + '\n' + body(P, 'static int pick(') + '\n'
src += r'''
// ---- the fake platform under bg_loop -----------------------------------------
#define BG_N 4
struct bgapp {
    int phase; struct prog *p; int (*tick)(uint32_t); struct bg_acct a;
    uint64_t due_us; uint32_t period_us, underruns_seen; uint64_t late, underruns, boosted; int spare;
};
static struct { struct bg_cfg cfg; struct bgapp app[BG_N]; } B;
static int music_only;
static ucontext_t sched_uc, uc[APPTHREADS_CONTEXTS];
static unsigned running;                                       // context index + 1
static uint64_t cpu_us[BG_N];
static int playing[BG_N];
static uint64_t buffer_us[BG_N], last_drain;                    // the player's stream: drains as time passes
static uint32_t underruns[BG_N];
static void advance(uint64_t us) {
    unsigned c = running;
    vnow += us;
    if (c > PIN_THREAD_MAX_WORKERS) cpu_us[c - PIN_THREAD_MAX_WORKERS - 1] += us;
}
static void drain(void) {
    uint64_t d = vnow - last_drain; last_drain = vnow;
    for (int i = 0; i < BG_N; i++) if (playing[i]) {
        if (buffer_us[i] <= d) { if (buffer_us[i] || d) underruns[i] += buffer_us[i] < d; buffer_us[i] = 0; }
        else buffer_us[i] -= d;
    }
}
static void yield_to_sched(void) { swapcontext(&uc[running-1], &sched_uc); }
static void appthreads_bg_sleep_until(uint64_t t) {
    struct native_worker *n = &native_workers[running-1];
    if (t > vnow) { n->wait_start = vnow; n->wait_timeout = t - vnow; n->blocked = 1; }
    yield_to_sched();
}
static uint64_t appthreads_bg_cpu_us(unsigned slot) { return cpu_us[slot]; }
static void appthreads_bg_class(unsigned slot, unsigned k) { native_workers[PIN_THREAD_MAX_WORKERS + slot].bg_class = k; }
static int bgsched_bg_playing_(const struct prog *p) { return playing[p->slot - 4]; }
#define bgsched_bg_playing bgsched_bg_playing_
static int media_waiting(const char *a) { (void)a; return 0; }
static int media_app_buffering(const char *a) { (void)a; return 0; }
static uint32_t ax_ou(const void *o) { return underruns[((const struct prog *)o)->slot - 4]; }
static uint32_t (*volatile ax_owner_underruns)(const void *) = ax_ou;   // weak in the kernel
'''
loop = body(B, 'static void bg_loop(struct bgapp *b)\n{')
src += 'static void bg_loop(struct bgapp *b);\n' + loop + r'''
// ---- programs -----------------------------------------------------------------
static uint64_t first_tick[BG_N], ticks[BG_N], max_gap[BG_N], last_tick[BG_N], max_wait[BG_N];
static uint64_t worker_runs;
static int tick_common(int i, uint32_t cost) {
    uint64_t due = B.app[i].due_us, wait = vnow > due ? vnow - due : 0;
    if (wait > max_wait[i] && ticks[i]) max_wait[i] = wait;
    if (ticks[i] && vnow - last_tick[i] > max_gap[i]) max_gap[i] = vnow - last_tick[i];
    if (!ticks[i]) first_tick[i] = vnow;
    last_tick[i] = vnow; ticks[i]++;
    advance(cost);
    return 0;
}
static int t_player(uint32_t b) { (void)b; drain(); buffer_us[0] = 400000; tick_common(0, 800); return 0; }   // refills 400 ms
static int t_mail(uint32_t b) { (void)b; return tick_common(1, 1200); }
static int t_social(uint32_t b) { (void)b; return tick_common(2, 1500); }
static int t_runaway(uint32_t b) { (void)b; return tick_common(3, 9000); }   // always over its 2 ms
static int (*ticks_fn[BG_N])(uint32_t) = { t_player, t_mail, t_social, t_runaway };
static void bg_entry(int i) { bg_loop(&B.app[i]); }
static void worker_entry(int i) {
    (void)i;
    for (;;) { advance(5000); worker_runs++; yield_to_sched(); }   // the front's workers: 5 ms between yields
}
static char stacks[APPTHREADS_CONTEXTS][65536];
int main(void) {
    bg_cfg_default(&B.cfg);
    static struct prog game = {0, PROG_RUNNING, "game"}, bgp[BG_N];
    for (int w = 0; w < 3; w++) {                              // three front workers, always ready
        struct native_worker *n = &native_workers[w];
        n->owner = &game; n->ready = 1;
        getcontext(&uc[w]); uc[w].uc_stack.ss_sp = stacks[w]; uc[w].uc_stack.ss_size = sizeof stacks[w]; uc[w].uc_link = 0;
        makecontext(&uc[w], (void (*)(void))worker_entry, 1, w);
    }
    for (int i = 0; i < BG_N; i++) {
        bgp[i].slot = 4 + i; bgp[i].state = PROG_RUNNING; snprintf(bgp[i].id, sizeof bgp[i].id, "bg%d", i);
        B.app[i].p = &bgp[i]; B.app[i].tick = ticks_fn[i]; B.app[i].phase = 2;
        unsigned c = PIN_THREAD_MAX_WORKERS + i;
        struct native_worker *n = &native_workers[c];
        n->owner = &bgp[i]; n->ready = 1; n->bg = 1; n->bg_class = 2;
        getcontext(&uc[c]); uc[c].uc_stack.ss_sp = stacks[c]; uc[c].uc_stack.ss_size = sizeof stacks[c]; uc[c].uc_link = 0;
        makecontext(&uc[c], (void (*)(void))bg_entry, 1, i);
    }
    playing[0] = 1; buffer_us[0] = 400000;
    while (vnow < 20000000) {                                  // 20 s of virtual time
        drain();
        int i = pick(0);
        if (i < 0) { vnow += 100; continue; }
        struct native_worker *n = &native_workers[i];
        n->claimed = 1; running = (unsigned)i + 1;
        swapcontext(&sched_uc, &uc[i]);
        running = 0; n->claimed = 0; n->last_run = vnow;
    }
    double period = B.cfg.period_frames * B.cfg.frame_us;
    for (int i = 0; i < BG_N; i++)
        printf("  bg%d: %llu ticks, longest gap %llu ms, longest wait past due %llu ms, late %llu, underruns %llu, boosted %llu, parked %d\n",
               i, (unsigned long long)ticks[i], (unsigned long long)max_gap[i] / 1000, (unsigned long long)max_wait[i] / 1000,
               (unsigned long long)B.app[i].late, (unsigned long long)B.app[i].underruns, (unsigned long long)B.app[i].boosted, B.app[i].a.parked);
    printf("  front workers: %llu runs of 5 ms (%.0f%% of core 2)\n", (unsigned long long)worker_runs, worker_runs * 5000.0 / vnow * 100);
    // the player: boosted to the front's class, it never waits past one worker run, never runs dry
    assert(underruns[0] == 0 && B.app[0].underruns == 0 && B.app[0].boosted == ticks[0]);
    assert(max_wait[0] <= 5000 && ticks[0] >= 20000000 / period - 2);
    // the others: on their period, at most an ageing step (20 ms) plus a worker run late
    for (int i = 1; i <= 2; i++) assert(ticks[i] >= 20000000 / period - 2 && max_wait[i] <= 26000 && !B.app[i].a.parked);
    // the runaway: parked after five overruns in a row, then never again
    assert(B.app[3].a.parked && ticks[3] == B.cfg.park_overruns);
    // and the front's workers still have the core most of the time
    assert(worker_runs * 5000.0 / vnow > 0.85);
    // an underrun halves the player's period: starve it once and look
    uint32_t before = B.app[0].period_us;
    underruns[0] += 1; uint64_t until = vnow + 2000000;
    while (vnow < until) {
        int i = pick(0); if (i < 0) { vnow += 100; continue; }
        struct native_worker *n = &native_workers[i];
        n->claimed = 1; running = (unsigned)i + 1; swapcontext(&sched_uc, &uc[i]); running = 0; n->claimed = 0; n->last_run = vnow;
    }
    assert(B.app[0].underruns == 1 && B.app[0].period_us == before / 2);
    puts("background loops PASS: 4 programs + 3 front workers on core 2; player boosted (no underruns, <=5 ms past due), others aged in, runaway parked, an underrun halves the period");
}
'''
run('bgloop', src, extra=('-Wno-clobbered', '-I' + str(ROOT / 'src/kernel'), '-DBGSCHED_HOST', str(ROOT / 'src/kernel/bgsched.c')))
