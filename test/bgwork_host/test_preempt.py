#!/usr/bin/env python3
"""Stage 4: the core 2/3 slice timer (appthreads_timer_irq). A context in its
own program's code is stopped there; in kernel code it is never stopped (the
timer looks again 50 us later); the foreground's timer is left to bgsched."""
from common import body, ROOT, run
P = 'src/kernel/appthreads_platform.c'
# the project owner's rule: workers are cooperative (the watchdog logs a runaway); the
# slice is armed only for background programs' loops unless switched on
plat = (ROOT / P).read_text()
assert '#define APPTHREADS_PREEMPT_WORKERS 0' in plat
assert body(P, 'static void schedule(unsigned cpu) {').count('slice_arm(SLICE_US)') == 1
assert 'if (n->bg || APPTHREADS_PREEMPT_WORKERS) slice_arm(SLICE_US);' in plat
irq = body(P, 'int appthreads_timer_irq(uint64_t *frame) {')
irq = irq.replace('__asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));', 'n->fpcr = 0x3000000; n->fpsr = 1;')
irq = irq.replace('__asm__ volatile("msr daifset, #2" ::: "memory");', 'masked_after++;')
src = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define PIN_THREAD_MAX_WORKERS 16u
#define APPTHREADS_CONTEXTS 24u
#define DEFER_US 50
struct prog { uint64_t base, size; };
struct ctx { uint64_t x[12], sp; };
static struct native_worker { struct ctx app; struct prog *owner; uint64_t fpcr, fpsr; } native_workers[APPTHREADS_CONTEXTS];
static struct scheduler_core { struct ctx kernel; unsigned current; } schedulers[2];
static uint32_t core = 2, spin_fg_core = 1;
static uint32_t smp_core_id(void) { return core; }
static uint64_t preemptions[2], defers[2], armed_us, offs, masked_after;
static int switched; static struct ctx *sw_save; static const struct ctx *sw_load;
static void slice_arm(uint64_t us) { armed_us = us; }
static void slice_off(void) { offs++; armed_us = 0; }
static void ctx_switch(struct ctx *save, const struct ctx *load) { switched++; sw_save = save; sw_load = load; }
'''
src += body(P, 'static int in_program(', macro=True) + '\n' + irq + r'''
int main(void) {
    static struct prog game = {0x1000000, 0x800000};
    uint64_t frame[34] = {0};
    native_workers[2].owner = &game; schedulers[0].current = 3;
    frame[31] = 0x1000400;                                            // in the game's code: stopped
    assert(appthreads_timer_irq(frame) == 1 && switched == 1 && preemptions[0] == 1);
    assert(sw_save == &native_workers[2].app && sw_load == &schedulers[0].kernel && masked_after == 1);
    assert(native_workers[2].fpcr == 0x3000000 && !armed_us);
    frame[31] = 0x80000;                                              // kernel code: looked at again in 50 us
    assert(appthreads_timer_irq(frame) == 1 && switched == 1 && defers[0] == 1 && armed_us == DEFER_US);
    frame[31] = 0x1800000;                                            // one past its end: not its code
    assert(appthreads_timer_irq(frame) == 1 && switched == 1 && defers[0] == 2);
    schedulers[0].current = 0;                                        // late: the context already left
    frame[31] = 0x1000400; assert(appthreads_timer_irq(frame) == 1 && switched == 1 && !armed_us);
    core = 3; schedulers[1].current = 3; spin_fg_core = 3;            // the foreground is on core 3: bgsched's
    assert(appthreads_timer_irq(frame) == 0 && switched == 1);
    spin_fg_core = 1; assert(appthreads_timer_irq(frame) == 1 && switched == 2 && preemptions[1] == 1);
    core = 1; assert(appthreads_timer_irq(frame) == 0);              // the foreground core: never
    core = 0; assert(appthreads_timer_irq(frame) == 0);
    puts("slice timer PASS: stopped in its own code, deferred in kernel code and past its image, late IRQ, foreground timer untouched");
}
'''
run('preempt', src)
