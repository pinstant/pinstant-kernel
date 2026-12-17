// Stage 3: foreground-only calls from loops on the worker cores (fgrelay.c).
// Workers are pthreads; the "foreground thread" runs fgrelay_run at presents.
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include "fgrelay.h"
#include "appthreads.h"
#include "pin_abi.h"
struct prog { int id; volatile int paused, cancel, parks, parked; };
static struct prog progs[3];
static __thread unsigned my_ctx;
static __thread struct prog *my_prog;
static struct prog *volatile cur;                 // the foreground's current program
unsigned appthreads_context(void) { return my_ctx; }
void appthreads_relax(void) { sched_yield(); }
void appthreads_wait_begin(unsigned i, uint64_t s, uint64_t t) { (void)i; (void)s; (void)t; }
void appthreads_wake(unsigned i) { (void)i; }
uint64_t appthreads_clock(void) { return 0; }
uint64_t appthreads_irq_save(void) { return 0; }
void appthreads_irq_restore(uint64_t f) { (void)f; }
int appthreads_lifecycle_pending(void) { return my_prog && (my_prog->paused || my_prog->cancel); }
int appthreads_checkpoint(void) {
    if (my_prog->cancel) pthread_exit(0);
    if (my_prog->paused) {
        __atomic_add_fetch(&my_prog->parks, 1, __ATOMIC_RELAXED); my_prog->parked = 1;
        while (my_prog->paused && !my_prog->cancel) sched_yield();
        my_prog->parked = 0;
    }
    if (my_prog->cancel) pthread_exit(0);
    return 0;
}
int64_t fgrelay_as(struct prog *owner, fgrelay_fn fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    struct prog *prev = cur; cur = owner; int64_t r = fn(a, b, c, d); cur = prev; return r;
}
static volatile int ran_as_wrong, calls;
static char shared_buf[3][16];
static int64_t toast(uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    (void)c; (void)d;
    struct prog *p = (struct prog *)(uintptr_t)a;
    if (cur != p) ran_as_wrong++;
    memcpy(shared_buf[p->id], (const void *)(uintptr_t)b, 8);     // the app pointer is live while it runs
    calls++;
    return p->id * 1000 + 7;
}
static volatile int stop_fg, stop_loops;
static void *fg(void *x) { (void)x; while (!stop_fg) { fgrelay_run(); sched_yield(); } return 0; }
static void *loop(void *x) {
    struct prog *p = x; my_prog = p; my_ctx = (unsigned)p->id + 1;
    char msg[8]; snprintf(msg, sizeof msg, "app%d", p->id);
    for (int i = 0; !stop_loops || i < 2000; i++) {
        int64_t r = fgrelay_call(p, toast, (uintptr_t)p, (uintptr_t)msg, 0, 0);
        assert(r == p->id * 1000 + 7 || r == PIN_E_ACCES);
        appthreads_checkpoint();
    }
    return 0;
}
int main(void) {
    for (int i = 0; i < 3; i++) progs[i].id = i;
    // on the foreground thread itself (owner NULL): at once, as before
    cur = &progs[0];
    assert(fgrelay_call(0, toast, (uintptr_t)&progs[0], (uintptr_t)"direct!", 0, 0) == 7 && calls == 1);
    cur = 0;
    pthread_t f, w[3];
    pthread_create(&f, 0, fg, 0);
    for (int i = 0; i < 3; i++) pthread_create(&w[i], 0, loop, &progs[i]);
    // pause one program while it relays: it parks (never stuck in the relay), the others go on
    for (int k = 0; k < 20; k++) {
        progs[1].paused = 1; int c0 = calls;
        while (!progs[1].parks) sched_yield();
        while (calls < c0 + 100) sched_yield();
        progs[1].paused = 0;
        while (progs[1].parked) sched_yield();         // it left the park before the next pause
        progs[1].parks = 0;
    }
    // stop one while it relays (stop_fg is off: nothing runs): owner_gone ends its call
    stop_fg = 1; pthread_join(f, 0);
    for (int i = 0; i < 200 && !fgrelay_pending(); i++) sched_yield();
    progs[2].cancel = 1; fgrelay_owner_gone(&progs[2]); pthread_join(w[2], 0);
    stop_fg = 0; pthread_create(&f, 0, fg, 0);
    stop_loops = 1;
    pthread_join(w[0], 0); pthread_join(w[1], 0);
    stop_fg = 1; pthread_join(f, 0);
    assert(!ran_as_wrong && !fgrelay_pending());
    assert(!strcmp(shared_buf[0], "app0") && !strcmp(shared_buf[1], "app1"));
    printf("fgrelay PASS: %d calls run as their owner on the foreground thread, pause parks mid-relay, stop ends posted calls\n", calls);
    return 0;
}
