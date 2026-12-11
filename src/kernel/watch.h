// watch.h - the app watcher: a game or app that stops responding is closed
// and the player is back on the dashboard, without a console reset.
//
// Heartbeat = the program made forward progress: any ABI pause point
// (present, vsync, event poll, yield, sleep) and anything that feeds the
// hardware watchdog (the kernel's own long loops, e.g. card I/O). A 10 Hz
// tick on the EL1 physical timer (CNTP, PPI 30; it shares bgsched.c's IRQ
// entry with the background-tick timer CNTHP) compares the last heartbeat
// with the limit for the kind of program. Hung: the program is stopped at
// the interrupted instruction (its registers stay on its own stack, so Wait
// can carry on exactly there) and the kernel asks the player:
//     "<Game> stopped responding"   [Wait] [Close]
// Close (or no answer in 30 s) tears it down like a force-quit, writes a
// crash report to system/logs/, and the dashboard comes back. Screensavers
// and microapps are closed silently; a program that ignores QUIT_REQUEST
// past its grace period is force-closed by the same tick. The dashboard
// itself (10 s) is relaunched silently, a suspended game kept; three hangs
// in 10 minutes and the recovery screen comes up instead. The hardware
// watchdog (15 s) stays for the kernel's own hangs.
// GPL-2.0-or-later (this project). Agent A.
#ifndef WATCH_H
#define WATCH_H

#include <stdint.h>

// ---- pure part (test/watch_host) ---------------------------------------

enum { WATCH_GAME = 0, WATCH_MODAL, WATCH_MICRO, WATCH_SAVER, WATCH_SHELL, WATCH_KINDS };
enum { WV_OK = 0, WV_ASK, WV_CLOSE };     // keep running / ask the player / close without asking

struct watch_cfg {
    uint32_t limit_ms[WATCH_KINDS];       // no heartbeat this long = hung (0 = never watched)
    uint32_t kernel_extra_ms;             // more when it is stuck inside an ABI call (driver)
    uint32_t loading_cap_ms;              // the most a "loading" hint may ask for
    uint32_t wait_ms;                     // what Wait gives it
    uint32_t ask_timeout_ms;              // no answer to the question: close
    uint32_t start_grace_ms;              // from the start to the first heartbeat (start-up, GPU init, assets)
};
void watch_cfg_default(struct watch_cfg *c);

struct watch_st {
    int kind;                             // WATCH_*
    int in_kernel;                        // interrupted inside kernel code (an ABI call)
    int started;                          // it reached a pause point since it was started
    uint64_t now_ms, beat_ms;             // now, last heartbeat
    uint64_t loading_until_ms;            // a loading hint holds until then (0 none)
    uint64_t wait_until_ms;               // the player chose Wait: fine until then
    uint64_t quit_deadline_ms;            // QUIT_REQUEST grace ends then (0 none)
};
// What to do with the program now.
int watch_verdict(const struct watch_cfg *c, const struct watch_st *s);
// Grant a loading hint of ms at now: the hold-until time (capped; 0 = end the hint).
uint64_t watch_loading_until(const struct watch_cfg *c, uint64_t now_ms, uint32_t ms);
// The "not responding" dialog's rounded corners as per-pixel alpha (pure).
void watch_round_corners(uint32_t *px, int w, int h, int stride, int r);

// ---- kernel part ----------------------------------------------------------
#ifndef WATCH_HOST
#include "kernel.h"

extern volatile uint64_t watch_beat_ticks;
// Forward progress (cheap: one counter read and a store). Called at ABI
// pause points and wherever the hardware watchdog is fed.
static inline void watch_beat(void) { watch_beat_ticks = read_cntpct(); }

struct prog;
// Around running a program (loader_run_prog, nesting allowed): watch p while
// it runs. Leaves IRQs masked and the timer off when it returns.
void watch_enter(struct prog *p);
void watch_leave(struct prog *p);
// At the program's pause points: IRQs back on for the watcher (something in
// the kernel may have masked them meanwhile).
void watch_pause_point(struct prog *p);
// p came back as PROG_HUNG: ask (or not) and decide. 1 = Wait (resume it with
// watch_resume_ctx()), 0 = closed (the caller tears it down).
int  watch_handle_hung(struct prog *p);
struct ctx *watch_resume_ctx(void);
// "Loading" hint from the program (ABI sys_loading): ms without heartbeats.
uint32_t watch_loading(struct prog *p, uint32_t ms);
#ifdef WATCH_SELFTEST
// Test kernels (EXTRA_CFLAGS=-DWATCH_SELFTEST): sys_log("watch-test: spin in
// kernel") never returns, to test a program stuck inside a kernel call.
#include <stddef.h>
void watch_selftest_log(const char *msg, size_t len);
#endif
// The tick in two halves (kept for SMP, docs/smp-design.md decision 6: core 0
// checks, the game's core preempts on SGI 1):
//   watch_check: is the front program hung? pc = where it is (to tell app
//     code from a kernel call). WV_* (records the verdict for the handling).
//   watch_preempt: on the program's core, from its interrupt: stop it and
//     switch to its loader (resumable exactly on Wait).
int  watch_check(uint64_t now_ticks, uint64_t pc);
void watch_preempt(uint64_t *frame);
// From bgsched.c's IRQ entry for PPI 30 (after EOI); frame as there.
void watch_irq(uint64_t *frame);
#define WATCH_PPI 30
#endif

#endif
