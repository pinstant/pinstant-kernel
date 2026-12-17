// liverun.c - a game that keeps running under the dashboard. See liverun.h
// and docs/live-run.md. GPL-2.0-or-later. Agent D.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "liverun.h"
#include "duo.h"

// ======================================================= pure part ======

uint32_t liverun_budget(uint64_t now_us, uint64_t last_latch_us, uint32_t frame_us)
{
    if (!last_latch_us || now_us < last_latch_us || !frame_us) return 0;
    uint64_t since = now_us - last_latch_us;
    if (since > 8ULL * frame_us) return LIVERUN_MIN_SLICE_US * 4;   // nobody is flipping: short slices, the caller polls between them
    uint64_t next = last_latch_us + (since / frame_us + 1) * frame_us;
    uint64_t room = next - now_us;
    if (room <= LIVERUN_MARGIN_US + LIVERUN_MIN_SLICE_US) return 0;
    room -= LIVERUN_MARGIN_US;
    return room > LIVERUN_MAX_SLICE_US ? LIVERUN_MAX_SLICE_US : (uint32_t)room;
}

void liverun_suggest(uint32_t rw, uint32_t rh, uint32_t sw, uint32_t sh, uint32_t *w, uint32_t *h)
{
    if (!sw || !sh) { *w = *h = 0; return; }
    // wide enough for the rectangle in both directions, in the screen's shape
    uint64_t need = rw;
    uint64_t by_h = ((uint64_t)rh * sw + sh - 1) / sh;
    if (by_h > need) need = by_h;
    if (need < LIVERUN_MIN_W) need = LIVERUN_MIN_W;
    need = (need + 31) / 32 * 32;
    if (need >= sw) { *w = sw; *h = sh; return; }
    uint32_t hh = (uint32_t)((need * sh + sw - 1) / sw);
    hh = (hh + 1) & ~1u;
    *w = (uint32_t)need;
    *h = hh > sh ? sh : hh;
}

int liverun_gpu_start_ok(uint64_t since_us, uint64_t left_us, uint32_t est_us)
{
    return since_us <= LIVERUN_GPU_EARLY_US || left_us >= (uint64_t)est_us + LIVERUN_GPU_SLACK_US;
}
uint32_t liverun_gpu_est(uint32_t est_us, uint64_t sample_us, int same_wait, uint32_t frame_us)
{
    if (!same_wait || sample_us > frame_us) sample_us = frame_us;
    return (uint32_t)((est_us * 3ULL + sample_us) / 4);
}
int liverun_div(uint32_t src_w, uint32_t src_h, uint32_t sug_w, uint32_t sug_h, uint64_t told_ms)
{
    if (!sug_w || !sug_h || !src_w || !src_h) return 1;
    if (told_ms < LIVERUN_SHRINK_GRACE_MS) return 1;
    return (uint64_t)src_w * src_h > 2ULL * sug_w * sug_h ? 2 : 1;
}

void liverun_gate_commit(struct liverun_gate *g, int shown, int div, uint64_t now_us)
{
    g->set_seq++;
    g->want_seq = shown ? g->set_seq : 0;
    g->want_flips = g->flips + (uint64_t)(div < 1 ? 1 : div);
    g->deadline_us = now_us + LIVERUN_GATE_MS * 1000ULL;
    g->pending = 1;
}

void liverun_gate_wait_flips(struct liverun_gate *g, int n, uint64_t now_us)
{
    g->want_seq = 0;
    g->want_flips = g->flips + (uint64_t)(n < 1 ? 1 : n);
    g->deadline_us = now_us + LIVERUN_GATE_MS * 1000ULL;
    g->pending = 1;
}

void liverun_gate_copied(struct liverun_gate *g, int direct)
{
    if (!direct && g->pending && g->want_seq == g->set_seq) g->want_seq = 0;
}

void liverun_gate_built(struct liverun_gate *g) { g->built_seq = g->set_seq; g->queued_seq = g->built_seq; }
void liverun_gate_latched(struct liverun_gate *g) { g->latched_seq = g->queued_seq; g->flips++; }

int liverun_gate_open(struct liverun_gate *g, uint64_t now_us)
{
    if (!g->pending) return 1;
    if ((g->flips >= g->want_flips && g->latched_seq >= g->want_seq) || now_us >= g->deadline_us) {
        g->pending = 0;
        return 1;
    }
    return 0;
}

static int allowed;                  // liverun_allow: the user's setting, off by default
void liverun_allow(int on) { __atomic_store_n(&allowed, on != 0, __ATOMIC_RELEASE); }
int  liverun_allowed(void) { return __atomic_load_n(&allowed, __ATOMIC_ACQUIRE); }

// ===================================================== kernel part ======
#ifndef LIVERUN_HOST
#include "pin_abi.h"
#include "pin_live_view.h"
#include "loader.h"
#include "loader_int.h"
#include "kernel.h"
#include "smp.h"
#include "fb.h"
#include "hvs.h"
#include "appplane.h"
#include "bgsched.h"
#include "appthreads.h"
#include "suspend.h"
#include "liveview.h"
#include "safestop.h"
#if USE_AUDIO
#include "audio.h"
#endif

void ctx_switch(struct ctx *save, const struct ctx *load);
void st_log(const char *fmt, ...);
uint64_t st_ms(void);
extern struct prog progs[];

// abi.c
void abi_liverun_background(struct prog *p);
void abi_liverun_foreground(struct prog *p);
int  abi_liverun_planes(struct prog *p, struct app_plane_hw *out);
void abi_liverun_events(struct prog *p);
void abi_liverun_feed(void);
void abi_event_push_ex(struct prog *p, int type, int code, int value, int value2, int device);

static inline void irq_on(void)  { __asm__ volatile("msr daifclr, #2" ::: "memory"); }
static inline void irq_off(void) { __asm__ volatile("msr daifset, #2" ::: "memory"); }
static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

enum { OUT_YIELDED = 0, OUT_PREEMPTED, OUT_FROZEN, OUT_EXITED };

static struct {
    struct prog *p;                     // the minified game, 0 = none
    struct prog *want;                  // asked to go under the dashboard at its next pause point
    int in_slice;
    struct ctx sched;                   // every slice comes back here
    struct ctx resume;                  // it was stopped in its own code: it continues here
    int resume_live;
    volatile int preempted;
    struct liverun_gate gate;
    uint64_t sleep_until;               // counter ticks: not runnable before (time_sleep)
    int first;                          // no slice yet (its sound is still held)
    int driving;                        // the kernel runs it itself (freeze, quit): no front flips to wait for
    struct app_plane_hw planes[APP_PLANES_MAX];
    int n_planes;
    int placed;                         // the shell shows its picture
    uint32_t sug_w, sug_h;              // the render size it was last told (0 = none)
    uint64_t told_ms;
    uint32_t rest_w, rest_h;
    int div;
    // counters (pinctl perf)
    uint64_t since_ms, slices, preempts, defers, yields, frames, cpu_us, max_us, front_waits, front_wait_us, late_us_max;
    uint64_t win_t0, win_frames, win_cpu; uint32_t fps_x10, cpu_pct;
    // its frames on the GPU (liverun_gpu_gate)
    uint64_t wait_t0;                   // when the front program's present wait began
    uint64_t gpu_t0, gpu_wait_no;       // its frame's first job: queued when, in which wait
    uint32_t gpu_est, frame_jobs;
    int texture_ready, queued_view, scanning_view;
    uint64_t gpu_holds;
} L;

int liverun_can(const struct prog *p)
{
    if (duo_is(p)) return 0;                         // a Duo pair is never minified (duo.c)
#if USE_LIVERUN
    // Not a game with a worker set: on the Pi 400 a Vulkan game (GPU work
    // from its workers) running under the dashboard hung the console within
    // ~10 s (2026-12-12, 7.1 test). Such a game is suspended instead when it
    // quiesces (pin_threads_quiesce), else Home asks to quit it, as in 7.0.
    return liverun_allowed() && p && p->slot == SLOT_GAME && p->state == PROG_RUNNING && !appthreads_owned(p) &&
           hvs_view_available() && bgsched_slice_timer_ok() && !p->quit_deadline && !p->kill_req;
#else
    (void)p; return 0;
#endif
}
void liverun_request(struct prog *p) { if (liverun_can(p) && !L.p) L.want = p; }
int  liverun_wanted(const struct prog *p) { return p && L.want == p; }
int  liverun_is(const struct prog *p) { return p && L.p == p; }
int  liverun_in_slice(void) { return L.in_slice; }
struct prog *liverun_game(void) { return L.p; }

static uint64_t serial;
uint64_t liverun_serial(void) { return serial; }
static void view_off(void) { hvs_view_place(0, 0, 0); hvs_view_set(0, 0); L.n_planes = 0; L.placed = 0; }

// On the game's context, at its pause point: it goes under the dashboard.
// It is left as a game held in memory (loader_run_prog returns
// LOADER_SUSPENDED and the shell starts), and continues from here in its
// first slice.
void liverun_enter(struct prog *p)
{
    L.want = 0;
    if (!liverun_can(p) || !abi_display_owned(p)) {     // behind its launch cover, or it is going: freeze it as before
        p->suspend_req = 1; p->susp_ram = 1;
        return;
    }
    st_log("liverun: %s keeps running under the dashboard", p->id);
    memset(&L.gate, 0, sizeof L.gate);
    L.texture_ready = L.queued_view = L.scanning_view = 0;
    L.resume_live = 0; L.first = 1; L.driving = 0; L.sleep_until = 0;
    L.sug_w = L.sug_h = L.rest_w = L.rest_h = 0; L.div = 1; L.placed = 0;
    L.gpu_est = LIVERUN_GPU_EST0_US; L.gpu_t0 = 0; L.frame_jobs = 0; L.gpu_holds = 0; L.wait_t0 = 0;
    L.since_ms = st_ms();
    L.slices = L.preempts = L.defers = L.yields = L.frames = L.cpu_us = L.max_us = 0;
    L.front_waits = L.front_wait_us = L.late_us_max = 0;
    L.win_t0 = 0; L.fps_x10 = L.cpu_pct = 0;
    ++serial;
    L.n_planes = abi_liverun_planes(p, L.planes);
    abi_liverun_background(p);                           // keys and pads let go
    abi_event_push_ex(p, PIN_EV_BACKGROUNDED, 0, (int)(PIN_BG_NO_INPUT | PIN_BG_THROTTLED), 0, 0);
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
    ax_owner_filter_paused(p, 0);                        // it stands still while the shell loads: swept shut inside what is queued
#endif
    L.p = p;
    p->susp_ram = 1;                                     // loader_run_prog: nothing to the card
    p->state = PROG_SUSPENDED;
    ctx_switch(&p->ctx, p->ret);
    // its first slice (or back in front): on with its frame
}

static void finish_exit(struct prog *p)
{
    st_log("liverun: %s ended under the dashboard (%d)", p->id, p->exit_code);
    view_off();
    L.p = 0;
    suspend_delete(suspend_key(p));
    abi_teardown(p);
    p->state = PROG_FREE;
    safestop_game_exited(p);
}

static void finish_frozen(struct prog *p)
{
    // frozen for real at its pause point (liverun_settle): the picture it froze on
    L.p = 0;
    liveview_capture_planes(suspend_key(p), L.planes, L.n_planes);
    view_off();
    st_log("liverun: %s frozen", p->id);
}

static int slice(uint32_t budget)
{
    struct prog *p = L.p, *prev = cur;
    const struct ctx *target = L.resume_live ? &L.resume : &p->ctx;
    L.resume_live = 0;
    p->ret = &L.sched;
    p->state = PROG_RUNNING;
    cur = p;
    L.preempted = 0;
    if (L.first) {
        L.first = 0;
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
        ax_owner_filter(p, AX_FILTER_MUFFLED, 0);        // heard through a wall from here on (media programs: nothing happens)
#endif
    }
    uint64_t t0 = us_now();
    uint64_t daif;
    __asm__ volatile("mrs %0, daif" : "=r"(daif));
    L.in_slice = 1;
    bgsched_slice_timer(budget);
    irq_on();
    ctx_switch(&L.sched, target);
    irq_off();
    bgsched_slice_timer(0);
    L.in_slice = 0;
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
    cur = prev;
    uint64_t used = us_now() - t0;
    L.slices++; L.cpu_us += used; L.win_cpu += used;
    if (used > L.max_us) L.max_us = used;
    if (used > budget && used - budget > L.late_us_max) L.late_us_max = used - budget;
    if (p->state == PROG_EXITED) { finish_exit(p); return OUT_EXITED; }
    if (p->state == PROG_SUSPENDED) { finish_frozen(p); return OUT_FROZEN; }
    p->state = PROG_SUSPENDED;                           // held again until its next slice
    if (L.preempted) { L.preempts++; return OUT_PREEMPTED; }
    L.yields++;
    return OUT_YIELDED;
}

// The slice timer, outside a background tick (bgsched.c bg_irq_c).
void liverun_timer_irq(uint64_t *frame)
{
    struct prog *p = L.p;
    if (!L.in_slice || !p) return;
    uint64_t elr = frame[31];
    if (elr >= p->base && elr < p->base + p->size) {     // in its own code: stop it here
        L.preempted = 1;
        L.resume_live = 1;
        ctx_switch(&L.resume, &L.sched);                 // ... and later carry on from here
        irq_off();                                       // no nested IRQ may clobber ELR/SPSR before the eret
        return;
    }
    L.defers++;                                          // in the kernel: once it is back in its own code
    bgsched_slice_timer(50);
}

static int runnable(void)
{
    if (L.sleep_until) {
        if (read_cntpct() < L.sleep_until) return 0;
        L.sleep_until = 0;
    }
    return liverun_gate_open(&L.gate, us_now());
}

static void window(void)
{
    uint64_t now = us_now();
    if (!L.win_t0) { L.win_t0 = now; L.win_frames = L.frames; L.win_cpu = 0; return; }
    if (now - L.win_t0 < 1000000) return;
    L.fps_x10 = (uint32_t)((L.frames - L.win_frames) * 10000000ULL / (now - L.win_t0));
    L.cpu_pct = (uint32_t)(L.win_cpu * 100 / (now - L.win_t0));
    L.win_t0 = now; L.win_frames = L.frames; L.win_cpu = 0;
}

void liverun_texture_ready(void) { L.texture_ready = 1; }
void liverun_front_built(void)
{
    if (!L.p) return;
    L.queued_view = hvs_view_shown(0);
    // A GPU-resolved texture is independent after its fence. Let the game
    // start the next frame during this flip's wait, except across a switch
    // to/from a direct plane which may still be scanning the old buffer.
    if (L.texture_ready) liverun_gate_copied(&L.gate, L.queued_view || L.scanning_view);
    L.texture_ready = 0;
    liverun_gate_built(&L.gate);
}

// Nothing to run until the latch: sleep to the next event (the core's event
// stream bounds it, 152 us) and count it as idle, as the scheduler's own wait
// does. A spin here showed the front core 100 % busy (and kept it hot) for as
// long as a game ran under the dashboard.
static void idle_wait(void)
{
    uint64_t m, t0 = read_cntpct();
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    __asm__ volatile("wfe" ::: "memory");
    smp_idle_add((uint32_t)(m & 3), read_cntpct() - t0);
}

// The front program's flip is queued: until it latches, the game runs.
void liverun_front_wait(void)
{
    uint64_t t0 = us_now();
    L.wait_t0 = t0;
    while (hvs_flip_queued()) {
        if (!L.p || !runnable()) { idle_wait(); continue; }
        uint32_t b = liverun_budget(us_now(), hvs_last_latch_us(), 16667);
        if (!b) { idle_wait(); continue; }
        slice(b);
    }
    if (L.p) {
        liverun_gate_latched(&L.gate);
        L.scanning_view = L.queued_view;
        L.front_waits++; L.front_wait_us += us_now() - t0;
        window();
    }
}

// ---- on the game's context ------------------------------------------------
void liverun_yield(struct prog *p)
{
    if (!L.in_slice || L.p != p) return;
    irq_off();
    ctx_switch(&p->ctx, &L.sched);
}

void liverun_gpu_gate(struct prog *p)
{
    if (L.p != p || !L.in_slice || L.driving) return;
    if (L.frame_jobs++) return;                          // the frame's first job decides
    int held = 0;
    for (;;) {
        uint64_t now = us_now(), vb = hvs_last_latch_us() + 16667;
        if (liverun_gpu_start_ok(now - L.wait_t0, vb > now ? vb - now : 0, L.gpu_est)) break;
        held = 1;
        liverun_yield(p);
        if (L.p != p || !L.in_slice || L.driving) break;
    }
    if (held) L.gpu_holds++;
    L.gpu_t0 = us_now(); L.gpu_wait_no = L.front_waits;
}
void liverun_gpu_done(struct prog *p)
{
    if (L.p != p || !L.gpu_t0) return;
    L.gpu_est = liverun_gpu_est(L.gpu_est, us_now() - L.gpu_t0, L.gpu_wait_no == L.front_waits, 16667);
    L.gpu_t0 = 0;
}

static void wait_gate(struct prog *p)
{
    while (L.p == p && L.in_slice && !runnable()) liverun_yield(p);
}

int liverun_present(struct prog *p, const struct app_plane_hw *pl, int n, int nowait)
{
    if (L.p != p) return 0;
    if (nowait && L.gate.pending && !liverun_gate_open(&L.gate, us_now())) return PIN_E_AGAIN;
    if (n > APP_PLANES_MAX) n = APP_PLANES_MAX;
    for (int i = 0; i < n; i++) L.planes[i] = pl[i];
    L.n_planes = n;
    if (L.placed) hvs_view_set(L.planes, L.n_planes);
    ++serial;
    L.frames++;
    L.frame_jobs = 0;
    if (L.sug_w && n > 0) L.div = liverun_div(pl[0].sw, pl[0].sh, L.sug_w, L.sug_h, st_ms() - L.told_ms);
    liverun_gate_commit(&L.gate, L.placed && n > 0, L.div, us_now());
    if (!nowait) wait_gate(p);
    return 0;
}

int liverun_poll(struct prog *p)
{
    if (L.p != p || !L.gate.pending) return 0;
    if (liverun_gate_open(&L.gate, us_now())) return 0;
    liverun_yield(p);
    return L.p == p && L.gate.pending && !liverun_gate_open(&L.gate, us_now()) ? PIN_E_AGAIN : 0;
}

void liverun_wait_flip(struct prog *p)
{
    if (L.p != p) return;
    if (!L.gate.pending) liverun_gate_wait_flips(&L.gate, 1, us_now());
    wait_gate(p);
}

void liverun_sleep_until(struct prog *p, uint64_t ticks)
{
    while (L.p == p && L.in_slice && read_cntpct() < ticks) {
        L.sleep_until = ticks;
        liverun_yield(p);
    }
    L.sleep_until = 0;
}

void liverun_pump(struct prog *p)
{
    abi_liverun_events(p);                               // its audio keeps asking for more
    prog_pause_point(p);                                 // quit, kill, the freeze before a snapshot
}

// ---- driven by the kernel ---------------------------------------------------
// Run it without a front program flipping (the caller is inside an ABI call
// of the shell, or the loader): step ms at a time until done() or the limit.
static int drive(int (*done)(void), uint32_t limit_ms)
{
    uint64_t end = st_ms() + limit_ms, tick = us_now();
    L.driving++;
    while (L.p && !done() && st_ms() < end) {
        abi_liverun_feed();
        if (us_now() - tick >= 16667) {                  // stands in for the front program's flips
            tick = us_now();
            liverun_gate_built(&L.gate);
            liverun_gate_latched(&L.gate);
        }
        if (!runnable()) { __asm__ volatile("yield"); continue; }
        slice(LIVERUN_DRIVE_STEP_US);
    }
    L.driving--;
    return !L.p || done();
}

static uint64_t until_ms;
static int time_up(void) { return st_ms() >= until_ms; }
static int gone(void) { return !L.p; }

int liverun_settle(struct prog *p)
{
    if (L.p != p) return 0;
    st_log("liverun: %s is frozen now (a snapshot, or another game starts)", p->id);
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
    ax_owner_filter(p, AX_FILTER_CLOSED, 0);             // swept shut while it still runs
    until_ms = st_ms() + AX_FILTER_DEF_RAMP_MS;
    drive(time_up, AX_FILTER_DEF_RAMP_MS + 50);
    if (L.p != p) return p->state == PROG_SUSPENDED ? 0 : -1;
#endif
    // The snapshot holds a game that believes it is in front at full size.
    abi_event_push_ex(p, PIN_EV_FOREGROUNDED, 0, 0, 0, 0);
    p->suspend_req = 1;
    p->susp_ram = 1;                                     // the caller writes the snapshot (or not)
    drive(gone, 3000);
    if (L.p == p) { st_log("liverun: %s did not freeze", p->id); return -1; }
    return p->state == PROG_SUSPENDED ? 0 : -1;
}

int liverun_quit(struct prog *p, uint32_t grace_ms)
{
    if (L.p != p) return -1;
    if (!grace_ms) grace_ms = 5000;
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
    ax_owner_filter(p, AX_FILTER_CLOSED, 0);
#endif
    abi_event_push(p, PIN_EV_QUIT_REQUEST, 0, (int)grace_ms);
    p->quit_deadline = st_ms() + grace_ms;
    drive(gone, grace_ms + 500);
    if (L.p == p) {                                      // stuck in a wait of the kernel's: closed where it is
        st_log("liverun: %s did not quit: closed", p->id);
        liverun_drop(p);
        suspend_delete(suspend_key(p));
        abi_teardown(p);
        p->state = PROG_FREE;
        safestop_game_exited(p);
        return -9;
    }
    return p->state == PROG_FREE ? p->exit_code : -9;
}

void liverun_drop(struct prog *p)
{
    if (L.want == p) L.want = 0;
    if (L.p != p) return;
    view_off();
    L.p = 0;
    L.resume_live = 0;
}

uint64_t liverun_front_us;                               // when the live game was last brought to the front
const struct ctx *liverun_to_front(struct prog *p)
{
    if (L.p != p) return &p->ctx;
    st_log("liverun: %s back in front after %llu ms: %llu frames, %llu slices (%llu stopped by the timer, %llu waits in the kernel), "
           "CPU %llu ms, longest slice %llu us, latest end %llu us over", p->id,
           (unsigned long long)(st_ms() - L.since_ms), (unsigned long long)L.frames, (unsigned long long)L.slices,
           (unsigned long long)L.preempts, (unsigned long long)L.defers, (unsigned long long)(L.cpu_us / 1000),
           (unsigned long long)L.max_us, (unsigned long long)L.late_us_max);
    liverun_front_us = us_now();                         // agent D: the hand-over timing in abi.c
    const struct ctx *go = L.resume_live ? &L.resume : &p->ctx;
    L.resume_live = 0;
    L.p = 0;
    L.gate.pending = 0;
    view_off();
#if USE_AUDIO && defined(AX_HAS_OWNER_FILTER)
    ax_owner_filter(p, AX_FILTER_OPEN, 0);
#endif
    abi_event_push_ex(p, PIN_EV_FOREGROUNDED, 0, 0, 0, 0);
    p->state = PROG_RUNNING;
    cur = p;
    abi_liverun_foreground(p);                           // input from neutral, its planes are the main planes again
    return go;
}

// ---- PLV1 -------------------------------------------------------------------
void liverun_forget_frame(struct prog *p)
{
    if (p && p == L.p) {
        view_off();
        ++serial;
    }
}

int liverun_view_planes(const struct app_plane_hw **pl)
{
    if (!L.p) return 0;
    if (pl) *pl = L.planes;
    return L.n_planes;
}

void liverun_placed(uint32_t w, uint32_t h, int shown, int rest)
{
    struct prog *p = L.p;
    if (!p) return;
    L.placed = shown;
    if (!shown) return;
    uint32_t sw, sh;
    liverun_suggest(w, h, width, height, &sw, &sh);
    // Growing is told at once (the morph back to full screen should not be
    // enlarged from a small picture for long); shrinking only at rest.
    int grow = L.sug_w && sw > L.sug_w + L.sug_w / 4;
    if (rest) { L.rest_w = w; L.rest_h = h; }
    if (!(rest || grow) || (sw == L.sug_w && sh == L.sug_h)) return;
    if (!L.sug_w && sw >= width) return;                 // never told anything and it is full size: nothing to say
    // a little smaller is not worth new buffers (the focused card is a few percent larger than the others)
    if (L.sug_w && sw < L.sug_w && (uint64_t)sw * 4 > (uint64_t)L.sug_w * 3) return;
    L.sug_w = sw; L.sug_h = sh;
    L.told_ms = st_ms();
    L.div = 1;
    abi_event_push_ex(p, PIN_EV_VIEW_CHANGED, 0, (int)sw, (int)sh, 0);
}

int liverun_perf_json(char *out, int n)
{
    struct prog *p = L.p;
    if (!p) return snprintf(out, (size_t)n, "{\"live\":false}");
    return snprintf(out, (size_t)n,
        "{\"live\":true,\"id\":\"%s\",\"ms\":%llu,\"fps_x10\":%u,\"cpu_pct\":%u,\"frames\":%llu,\"slices\":%llu,\"preempted\":%llu,"
        "\"kernel_defers\":%llu,\"yields\":%llu,\"cpu_us\":%llu,\"slice_max_us\":%llu,\"late_max_us\":%llu,"
        "\"front_waits\":%llu,\"front_wait_us\":%llu,\"render_w\":%u,\"render_h\":%u,\"suggested_w\":%u,\"suggested_h\":%u,"
        "\"shown_w\":%u,\"shown_h\":%u,\"placed\":%s,\"div\":%d,\"gpu_est_us\":%u,\"gpu_holds\":%llu}",
        p->egame_id[0] ? p->egame_id : p->id, (unsigned long long)(st_ms() - L.since_ms), L.fps_x10, L.cpu_pct,
        (unsigned long long)L.frames, (unsigned long long)L.slices, (unsigned long long)L.preempts,
        (unsigned long long)L.defers, (unsigned long long)L.yields, (unsigned long long)L.cpu_us,
        (unsigned long long)L.max_us, (unsigned long long)L.late_us_max,
        (unsigned long long)L.front_waits, (unsigned long long)L.front_wait_us,
        L.n_planes ? L.planes[0].sw : 0, L.n_planes ? L.planes[0].sh : 0, L.sug_w, L.sug_h, L.rest_w, L.rest_h,
        L.placed ? "true" : "false", L.div, L.gpu_est, (unsigned long long)L.gpu_holds);
}
#endif
