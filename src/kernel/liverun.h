// liverun.h - a game that keeps running under the dashboard ("minified").
// docs/live-run.md. GPL-2.0-or-later. Agent D.
//
// The shape: one core, two programs. The dashboard is the front program on
// core 1 as before. The game it came from stays loaded exactly as a game
// held in memory does (PROG_SUSPENDED in the game slot, so every existing
// path that knows a held game keeps working), but it is "live": while the
// front program waits for its flip to latch, the kernel runs the game in
// slices on the same core. A slice ends when the game reaches a wait of its
// own (its commit, a vsync wait, a GPU fence) or when the slice timer
// (CNTHP, the background-tick interrupt of bgsched.c) stops it in its own
// code. Kernel code is never preempted and never runs on two cores for two
// programs, so the ABI stays "main only". The GPU queue and the audio mixer
// already run on core 0 and take jobs and samples from both programs.
//
// The game's planes go to the display's view set (hvs.c) instead of the main
// planes; the shell places them with PLV1 place(). It gets no input, is told
// PIN_EV_BACKGROUNDED / PIN_EV_VIEW_CHANGED / PIN_EV_FOREGROUNDED and is
// muffled through the owner filter.
//
// Pure part (budget, pacing gate, sizes): host-tested, test/liverun_host.
#ifndef LIVERUN_H
#define LIVERUN_H
#include <stdint.h>

#ifndef USE_LIVERUN
#define USE_LIVERUN 1
#endif

#define LIVERUN_MARGIN_US     1500     // a slice ends this long before the vblank the front program waits for
#define LIVERUN_MIN_SLICE_US  300      // less than this is not worth two context switches
#define LIVERUN_MAX_SLICE_US  14000
#define LIVERUN_GATE_MS       100      // a commit never waits longer than this for the front program's flip
#define LIVERUN_SHRINK_GRACE_MS 1500   // a game that still renders big this long after VIEW_CHANGED is paced at half rate
#define LIVERUN_MIN_W         320      // the smallest render size suggested
#define LIVERUN_DRIVE_STEP_US 8000     // slices when the kernel drives the game itself (freeze, quit)

// ---- pure ----------------------------------------------------------------
// Microseconds a slice may take now: up to the next vblank (predicted from
// the last latch) less the margin. 0 = no slice.
uint32_t liverun_budget(uint64_t now_us, uint64_t last_latch_us, uint32_t frame_us);

// The render size suggested for a picture shown rw x rh on an sw x sh
// screen: never smaller than what is shown (so the display never enlarges
// it), the screen's shape, width a multiple of 32, height even.
void liverun_suggest(uint32_t rw, uint32_t rh, uint32_t sw, uint32_t sh, uint32_t *w, uint32_t *h);

// 1 = every front flip, 2 = every second one: a game that was told a
// smaller size told_ms ago and still commits a plane more than twice that
// area is paced at half rate (the compatibility path).
int liverun_div(uint32_t src_w, uint32_t src_h, uint32_t sug_w, uint32_t sug_h, uint64_t told_ms);
// The GPU is one queue, first in first out, and a job that has started is
// not stopped. So a frame of the game starts on the GPU only when it should
// be done before the front program needs the GPU again: at the start of the
// front program's wait for its flip (since_us = how long that wait has
// lasted), or later when what is left before the vblank (left_us) covers
// what its frames take (est_us).
#define LIVERUN_GPU_EARLY_US 1000
#define LIVERUN_GPU_SLACK_US 500
#define LIVERUN_GPU_EST0_US  4000
int liverun_gpu_start_ok(uint64_t since_us, uint64_t left_us, uint32_t est_us);
// ... est_us after a frame that took sample_us (same_wait 0: it was not done within the wait it started in).
uint32_t liverun_gpu_est(uint32_t est_us, uint64_t sample_us, int same_wait, uint32_t frame_us);

// The pacing gate. A commit of the minified game is shown by the front
// program's next display list, so the game may only go on (and draw into
// the buffer it showed before) once a list built after its commit has
// latched, and not before `div` front flips.
struct liverun_gate {
    uint64_t set_seq;        // commits of the game so far
    uint64_t built_seq;      // set_seq when the front program last built a list
    uint64_t queued_seq;     // ... of the list that is waiting for its vblank
    uint64_t latched_seq;    // ... of the list on screen
    uint64_t flips;          // front flips latched
    uint64_t want_seq, want_flips, deadline_us;
    int pending;
};
void liverun_gate_commit(struct liverun_gate *g, int shown, int div, uint64_t now_us);
void liverun_gate_wait_flips(struct liverun_gate *g, int n, uint64_t now_us);   // a vsync wait
// A completed texture resolve no longer borrows the game BO. Only the
// frame-rate divisor remains once direct scanout has retired.
void liverun_gate_copied(struct liverun_gate *g, int direct);
void liverun_gate_built(struct liverun_gate *g);
void liverun_gate_latched(struct liverun_gate *g);
int  liverun_gate_open(struct liverun_gate *g, uint64_t now_us);                // 1 = the game may go on

// ---- kernel ---------------------------------------------------------------
#ifndef LIVERUN_HOST
struct prog;
struct ctx;
struct app_plane_hw;

// The user's setting "Keep games running in the background" (dashboard,
// Settings > System; off by default). The shell says it with its stay call
// (app_launch(NULL, "" | "off", PIN_LAUNCH_F_STAY), loader_shell_stay). Off:
// liverun_can() is 0 and a game is frozen on Home exactly as in OS 6.
// Kept across shell restarts and evictions; 0 at boot until a shell asks.
void liverun_allow(int on);
int  liverun_allowed(void);
int  liverun_can(const struct prog *p);               // p (the front game) can go on running under the dashboard
void liverun_request(struct prog *p);                 // hold Home / "Dashboard": at its next pause point
int  liverun_wanted(const struct prog *p);
void liverun_enter(struct prog *p);                   // on p's context, from prog_pause_point
int  liverun_is(const struct prog *p);                // p is the minified game (in a slice or between slices)
int  liverun_in_slice(void);
struct prog *liverun_game(void);

// loader.c: p comes back to the front; the context to continue it on.
const struct ctx *liverun_to_front(struct prog *p);

// abi.c, the front program's flip: the list is built / wait for the queued flip, the game runs meanwhile.
void liverun_front_built(void);
void liverun_front_wait(void);

// abi.c, on the game's context
int  liverun_present(struct prog *p, const struct app_plane_hw *pl, int n, int nowait);   // its commit
int  liverun_poll(struct prog *p);                    // PIN_COMMIT_POLL
void liverun_wait_flip(struct prog *p);               // display_wait_vsync
void liverun_yield(struct prog *p);                   // inside a kernel wait: let the front program on
void liverun_gpu_gate(struct prog *p);                // before a render job of its is queued
void liverun_gpu_done(struct prog *p);                // a wait for its jobs came back done
void liverun_sleep_until(struct prog *p, uint64_t ticks);
void liverun_pump(struct prog *p);                    // its pause point

// The game must be frozen for real (a snapshot, another game launches): the
// sound is swept shut, it is told FOREGROUNDED and SUSPENDING and run until
// it freezes. 0 frozen (or p was not live), -1 it did not freeze.
int  liverun_settle(struct prog *p);
// Quit it where it is (QUIT_REQUEST, then forced): exit code, or -9.
int  liverun_quit(struct prog *p, uint32_t grace_ms);
void liverun_drop(struct prog *p);                    // it is being torn down: forget it

void liverun_timer_irq(uint64_t *frame);              // bgsched.c: the slice timer fired outside a background tick

// PLV1 (abi.c)
uint64_t liverun_serial(void);
void liverun_forget_frame(struct prog *p);
int  liverun_view_planes(const struct app_plane_hw **pl);        // its last committed planes (0 = none to show)
void liverun_texture_ready(void);
void liverun_placed(uint32_t w, uint32_t h, int shown, int rest); // the shell placed its picture
int  liverun_perf_json(char *out, int n);
#endif
#endif
