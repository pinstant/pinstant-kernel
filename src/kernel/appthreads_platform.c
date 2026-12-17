// Cooperative application contexts scheduled across two worker cores.
// GPL-2.0-or-later.
#include "appthreads.h"
#include "loader_int.h"
#include "loader.h"
#include "smp.h"
#include "duo.h"
#include "spin.h"
#include "kernel.h"
#include "storage_int.h"
#include <string.h>
#include <stdio.h>
#include "klog.h"
#include "liverun.h"
#include "gic.h"
#include "boot_motion.h"
#if APP_THREADS_PROBE_BOOT >= 2
#include "../net/net.h"
#include "sysui.h"
#endif

void ctx_switch(struct ctx *save, const struct ctx *load);
// One run queue for both worker cores: a ready worker runs on whichever
// scheduler claims it (`claimed`), so a worker moves between core 2 and
// core 3 at its yields. All programs share one address space at EL2, so a
// move needs no guest state beyond the context's own registers, FPCR/FPSR
// and the explicit TLS pointer (appthreads.c).
static struct native_worker {
    struct ctx app;
    struct prog *owner;
    uint32_t ready, finished, blocked, claimed;
    uint64_t wait_start, wait_timeout;
    uint64_t last_run;              // CNTPCT when it last left a core (ageing)
    uint64_t fpcr, fpsr;
    // background loops (APPTHREADS_BG contexts after the workers; bgsched.c)
    uint32_t bg, bg_class, stop, running_on;
    uint64_t cpu_ticks;             // time it has run, all slices
} native_workers[APPTHREADS_CONTEXTS];
static struct scheduler_core {
    struct ctx kernel;
    unsigned started, current;
    uint64_t entered;               // CNTPCT the current worker was switched in (the watchdog)
} schedulers[2];
extern void appthreads_trampoline(void);
__asm__(
    ".text\n.balign 16\n.global appthreads_trampoline\n"
    "appthreads_trampoline:\n"
    "mov x0, x19\nmov x29, #0\nbl appthreads_worker\n1: b 1b\n");

int appthreads_available(void) {
#ifndef USE_APP_THREADS
#define USE_APP_THREADS 1
#endif
#if USE_APP_THREADS && USE_SMP >= 2
    return spin_live && smp_cpu[2].alive && smp_cpu[3].alive;
#else
    return 0;
#endif
}
unsigned appthreads_context(void) {
    uint32_t core = smp_core_id();
    return core == spin_fg_core ? 0 : core >= 2 && schedulers[core-2].current ?
        schedulers[core-2].current : APPTHREADS_CONTEXTS+1;
}
// Off the foreground core, inside a context: its program. Else NULL (the
// caller is the foreground thread, or a core with no context running).
struct prog *appthreads_context_owner(void) {
    uint32_t core = smp_core_id();
    if (core < 2 || core > 3 || core == spin_fg_core) return 0;
    unsigned c = __atomic_load_n(&schedulers[core-2].current, __ATOMIC_ACQUIRE);
    return c && c <= APPTHREADS_CONTEXTS ? native_workers[c-1].owner : 0;
}
struct prog *appthreads_foreground(void) {
    return appthreads_context() == 0 && cur &&
        (cur->slot == SLOT_GAME || cur->slot == SLOT_SHELL || cur->slot == SLOT_SAVER || cur->slot == SLOT_MICRO) &&
        cur->state == PROG_RUNNING && loader_front(0) == cur->slot &&
        (!loader_overlay_active() || loader_live_panel(cur)) ? cur : 0;
}
// The main context's program: the one in front, or a game running under the
// dashboard (liverun.c) while its own main runs a slice. A worker's: its owner.
static struct prog *calling_program(void) {
    unsigned c = appthreads_context();
    if (c == 0) {
        struct prog *p = appthreads_foreground();
        if (!p && cur && cur->state == PROG_RUNNING && liverun_is(cur)) p = cur;
        return p;
    }
    return c <= APPTHREADS_CONTEXTS ? native_workers[c-1].owner : 0;
}
struct prog *appthreads_caller(void) { return calling_program(); }
int appthreads_range(const void *pointer, uint64_t size, int kind) {
    struct prog *p = calling_program();
    if (!p || !pointer || !size) return 0;
    uint64_t base = kind == 2 ? p->heap_base : p->base;
    uint64_t length = kind == 1 ? p->image_size : kind == 2 ? p->heap_size : p->size;
    uint64_t address = (uint64_t)(uintptr_t)pointer;
    if (kind == 1 && (address & 3)) return 0;
    return address >= base && address-base < length && size <= length-(address-base);
}
// Performance overlay: CNTPCT ticks each worker core spent inside an app
// worker thread (two counter reads per switch; read from core 0).
static uint64_t worker_run_ticks[2];
uint64_t appthreads_run_ticks(unsigned cpu) {
    return cpu < 2 ? __atomic_load_n(&worker_run_ticks[cpu], __ATOMIC_RELAXED) : 0;
}
// Who goes first: the program in front's workers, then a game running under
// the dashboard, then the rest (a screensaver's parent, apps behind). A
// worker that has waited 20 ms runs next whatever its class, so a
// busy front program slows the others down but never stops them.
static unsigned klass(const struct prog *p) {
    if (!p) return 3;
    if (p->slot == loader_front(0) && p->state == PROG_RUNNING) return 0;
    return liverun_is(p) ? 1 : 2;
}
// Core 3 is shared with the system side (docs/smp-foreground.md): it runs a
// worker only for a program that may spill there (worker_cores 2) and only
// while core 2 is busy with another worker.
static int may_run(unsigned cpu, const struct native_worker *n) {
    if (cpu == 0) return 1;
    return appthreads_worker_cores(n->owner) >= 2 && __atomic_load_n(&schedulers[0].current, __ATOMIC_RELAXED);
}
static int pick(unsigned cpu) {
    uint64_t now = read_cntpct(), us = appthreads_clock(), ageing = read_cntfrq() / 50;   // 20 ms
    int best = -1;
    unsigned best_class = 4;
    uint64_t best_last = UINT64_MAX;
    for (unsigned i=0; i<APPTHREADS_CONTEXTS; i++) {
        struct native_worker *n = &native_workers[i];
        if (!__atomic_load_n(&n->ready, __ATOMIC_ACQUIRE) || __atomic_load_n(&n->claimed, __ATOMIC_ACQUIRE)) continue;
        if (n->bg && (cpu != 0 || __atomic_load_n(&n->stop, __ATOMIC_ACQUIRE))) continue;   // background loops: core 2
        if (__atomic_load_n(&n->blocked, __ATOMIC_ACQUIRE)) {
            if (n->wait_timeout == UINT64_MAX || us-n->wait_start < n->wait_timeout) continue;
            __atomic_store_n(&n->blocked, 0, __ATOMIC_RELEASE);
        }
        if (!n->bg && !may_run(cpu, n)) continue;
        unsigned k = now - n->last_run >= ageing ? 0 : n->bg ? __atomic_load_n(&n->bg_class, __ATOMIC_RELAXED) : klass(n->owner);
        if (k < best_class || (k == best_class && n->last_run < best_last)) { best = (int)i; best_class = k; best_last = n->last_run; }
    }
    return best;
}
// ---- the slice timer (core 2 and 3) -------------------------------------
// A context runs with IRQs on and the EL2 hypervisor timer (CNTHP, PPI 26,
// this core's bank) armed for its slice. When it fires in the program's own
// code, the context is stopped right there (the IRQ frame on its stack keeps
// every register) and the scheduler picks again; resuming it returns into
// the handler, which erets back into the program (bgsched.c does the same for
// background ticks on the foreground core). In kernel code (an ABI call, a
// PTH1 wait) it is never stopped: the timer looks again 50 us later.
#define SLICE_US  20000         // a background loop that does not yield runs this long before others get the core
// the project owner's rule: workers are cooperative, the watchdog (appthreads_watch) logs
// one that never yields; only background programs' loops (bgsched.c) are
// stopped by the slice timer. 1 = workers too (the same code path).
#ifndef APPTHREADS_PREEMPT_WORKERS
#define APPTHREADS_PREEMPT_WORKERS 0
#endif
#define DEFER_US  50
static void slice_arm(uint64_t us) {
    uint64_t t = us * read_cntfrq() / 1000000;
    __asm__ volatile("msr cnthp_tval_el2, %0; msr cnthp_ctl_el2, %1; isb" :: "r"(t ? t : 1), "r"(1ULL) : "memory");
}
static void slice_off(void) { __asm__ volatile("msr cnthp_ctl_el2, %0; isb" :: "r"(2ULL) : "memory"); }
static uint64_t preemptions[2], defers[2];
static int in_program(const struct prog *p, uint64_t pc) { return p && pc >= p->base && pc < p->base + p->size; }
// bgsched.c's IRQ entry, for PPI 26 (after EOI): 1 = it was this core's slice.
int appthreads_timer_irq(uint64_t *frame) {
    uint32_t core = smp_core_id();
    if (core < 2 || core > 3 || core == spin_fg_core) return 0;   // the foreground's timer (bgsched, liverun)
    struct scheduler_core *s = &schedulers[core-2];
    unsigned c = __atomic_load_n(&s->current, __ATOMIC_ACQUIRE);
    slice_off();
    if (!c || c > APPTHREADS_CONTEXTS) return 1;                    // late: the context already left
    struct native_worker *n = &native_workers[c-1];
    if (!in_program(n->owner, frame[31])) { defers[core-2]++; slice_arm(DEFER_US); return 1; }
    preemptions[core-2]++;
    __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
    ctx_switch(&n->app, &s->kernel);                               // stopped mid-instruction stream
    __asm__ volatile("msr daifset, #2" ::: "memory");             // resumed: no IRQ until the eret
    return 1;
}
uint64_t appthreads_preemptions(unsigned cpu) { return cpu < 2 ? preemptions[cpu] : 0; }
static void slice_core_init(void) {
    uint64_t hcr;
    __asm__ volatile("mrs %0, hcr_el2" : "=r"(hcr));
    __asm__ volatile("msr hcr_el2, %0; isb" :: "r"(hcr | (1ull << 4)) : "memory");   // IMO: physical IRQs to EL2
    gic_init_cpu();
    gic_enable(GIC_PPI_CNTHP, 0xA0);
    slice_off();
}
static void schedule(unsigned cpu) {
    struct scheduler_core *s = &schedulers[cpu];
    slice_core_init();
    // The EL2 event stream bounds idle sleep without needing an IRQ handler.
    uint64_t ctl;
    __asm__ volatile("mrs %0, cnthctl_el2" : "=r"(ctl));
    ctl = (ctl & ~0xF8ull) | ((uint64_t)12 << 4) | 4;
    __asm__ volatile("msr cnthctl_el2, %0; isb" :: "r"(ctl) : "memory");
    for (;;) {
        int ran = 0;
        // Core 3: the foreground thread, when it has hopped here, runs until
        // it hops away again (smp.c). Workers on this core wait meanwhile.
        if (cpu == 1 && smp_fg_take(&s->kernel)) ran = 1;
        // Pinstant Duo (duo.c): copy 2 of a pair runs on core 3 while copy 1
        // has the foreground thread on core 1; until it ends nothing else runs here.
        if (cpu == 1 && duo_take(&s->kernel)) ran = 1;
        int i = pick(cpu);
        uint32_t no = 0;
        if (i >= 0 && __atomic_compare_exchange_n(&native_workers[i].claimed, &no, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            struct native_worker *n = &native_workers[i];
            // re-check under the claim: the other core may have run it meanwhile
            if (!__atomic_load_n(&n->ready, __ATOMIC_ACQUIRE) || __atomic_load_n(&n->blocked, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&n->claimed, 0, __ATOMIC_RELEASE);
                continue;
            }
            ran = 1;
            uint64_t kernel_fpcr, kernel_fpsr;
            __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(kernel_fpcr), "=r"(kernel_fpsr));
            __asm__ volatile("msr fpcr, %0; msr fpsr, %1; isb" :: "r"(n->fpcr), "r"(n->fpsr) : "memory");
            // Pair with the loader's broadcast I-cache invalidation before
            // executing a newly loaded (or restored) program on this PE.
            __asm__ volatile("isb" ::: "memory");
            uint64_t entered = read_cntpct();
            s->entered = entered;
            __atomic_store_n(&s->current, (unsigned)i+1, __ATOMIC_RELEASE);
            if (n->bg || APPTHREADS_PREEMPT_WORKERS) slice_arm(SLICE_US);
            __asm__ volatile("msr daifclr, #2" ::: "memory");   // its code runs with the slice timer live
            ctx_switch(&s->kernel, &n->app);
            __asm__ volatile("msr daifset, #2" ::: "memory");
            slice_off();
            uint64_t left = read_cntpct();
            __atomic_store_n(&worker_run_ticks[cpu], worker_run_ticks[cpu] + (left - entered), __ATOMIC_RELAXED);
            __asm__ volatile("msr fpcr, %0; msr fpsr, %1; isb" :: "r"(kernel_fpcr), "r"(kernel_fpsr) : "memory");
            __atomic_store_n(&s->current, 0, __ATOMIC_RELEASE);
            n->last_run = left;
            n->cpu_ticks += left - entered;
            if (n->finished) {
                n->owner = 0;
                __atomic_store_n(&n->ready, 0, __ATOMIC_RELEASE);
                __atomic_store_n(&n->claimed, 0, __ATOMIC_RELEASE);
                // No instruction after this publication touches the app stack.
                appthreads_retired((unsigned)i+1);
            } else __atomic_store_n(&n->claimed, 0, __ATOMIC_RELEASE);   // its context is saved: either core may take it
        }
        if (!ran) {
            uint64_t t0 = read_cntpct();
            __asm__ volatile("wfe" ::: "memory");
            smp_idle_add(cpu + 2, read_cntpct() - t0);
        }
    }
}
// Core 0 (chore): a worker that has not yielded for a second is starving
// whatever shares its core. There is no preemption: say so in the log once
// per stretch (perf shows it too), so the program can be fixed.
static uint64_t longest_ticks;
void appthreads_watch(void) {
    static uint64_t next, warned[2];
    uint64_t now = read_cntpct(), f = read_cntfrq();
    if (now < next) return;
    next = now + f / 10;
    for (unsigned cpu = 0; cpu < 2; cpu++) {
        // entered is written just before current: read it on both sides so a
        // context switched in meanwhile (entered later than now) is not seen
        // as one that has run "forever" (an unsigned wrap)
        uint64_t in0 = __atomic_load_n(&schedulers[cpu].entered, __ATOMIC_ACQUIRE);
        unsigned c = __atomic_load_n(&schedulers[cpu].current, __ATOMIC_ACQUIRE);
        uint64_t in = __atomic_load_n(&schedulers[cpu].entered, __ATOMIC_ACQUIRE);
        if (in != in0 || in > now) c = 0;
        uint64_t ran = c ? now - in : 0;
        if (ran > longest_ticks) longest_ticks = ran;
        if (c && ran > f && warned[cpu] != in && spin_trylock(L_LOG)) {
            struct prog *o = native_workers[c-1].owner;
            char line[160];
            snprintf(line, sizeof line, "workers: %s's worker %u has run %llu ms on core %u without yielding\n",
                     o ? o->id : "?", c, (unsigned long long)(ran * 1000 / f), cpu + 2);
            klog_puts(line);
            spin_unlock(L_LOG);
            warned[cpu] = in;
        }
    }
}
uint64_t appthreads_longest_run_us(void) { return longest_ticks * 1000000 / read_cntfrq(); }
static void run_one(void) { schedule(0); }
static void run_two(void) { schedule(1); }
int appthreads_core3_loop(void) {
    struct scheduler_core *s = &schedulers[1];
    if (!s->started) {
        boot_motion_yield_core(3);   // the boot animation's helper parts leave core 3 first
        if (smp_run_on(3, run_two)) return -1;
        s->started = 1;
    }
    return 0;
}
// Core 2 is the workers' core, for every program. Core 3 is shared with the
// system side (docs/smp-foreground.md): the workers of a program that asked
// for it (pin_threads_shared_core(t, 1)) spill there (may_run) while core 2
// is busy and the foreground thread is not on core 3. The dashboard in front
// runs on core 3, so it never waits for a worker there.
uint32_t appthreads_default_cores(const struct prog *p) { (void)p; return 1; }
int appthreads_launch(unsigned index, struct prog *owner, void *stack, uint64_t size) {
    struct scheduler_core *s = &schedulers[0];
    if (!s->started) {
        boot_motion_yield_core(2);   // the boot animation leaves the core first
        if (smp_run_on(2, run_one)) return PIN_E_BUSY;
        s->started = 1;
    }
    if (spin_fg_core != 3) appthreads_core3_loop();      // the spill core (fails harmlessly while busy)
    struct native_worker *n = &native_workers[index-1];
    memset(&n->app, 0, sizeof(n->app));
    n->owner = owner;
    n->app.x[0] = index; // x19 -> trampoline's argument
    n->app.x[11] = (uint64_t)(uintptr_t)appthreads_trampoline;
    n->app.sp = (uint64_t)(uintptr_t)stack + size;
    n->finished = 0;
    __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
    n->blocked = 0;
    n->claimed = 0;
    n->last_run = read_cntpct();
    __atomic_store_n(&n->ready, 1, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
    return 0;
}
// ---- background loops (bgsched.c) -------------------------------------------
// Context APPTHREADS_BG_FIRST + slot. It starts at the program's own entry
// context and runs on core 2 only, in its own class (bgsched sets it: 2
// normally, 0 for a music player at its deadline).
static int bg_exit_code[APPTHREADS_BG];
static uint32_t bg_ended[APPTHREADS_BG];
static unsigned bg_index(unsigned slot) { return APPTHREADS_BG_FIRST + slot; }
int appthreads_bg_launch(unsigned slot, struct prog *owner, const struct ctx *start) {
    if (slot >= APPTHREADS_BG) return PIN_E_INVAL;
    struct scheduler_core *s = &schedulers[0];
    if (!s->started) {
        boot_motion_yield_core(2);
        if (smp_run_on(2, run_one)) return PIN_E_BUSY;
        s->started = 1;
    }
    struct native_worker *n = &native_workers[bg_index(slot)-1];
    if (__atomic_load_n(&n->ready, __ATOMIC_ACQUIRE)) return PIN_E_BUSY;
    n->app = *start;
    n->owner = owner;
    n->finished = 0; n->blocked = 0; n->claimed = 0; n->stop = 0; n->cpu_ticks = 0;
    n->bg = 1; n->bg_class = 2;
    bg_ended[slot] = 0; bg_exit_code[slot] = 0;
    __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
    n->last_run = read_cntpct();
    __atomic_store_n(&n->ready, 1, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
    return 0;
}
// The calling context's background slot + 1, or 0.
unsigned appthreads_bg_self(void) {
    unsigned c = appthreads_context();
    return c >= APPTHREADS_BG_FIRST && c < APPTHREADS_BG_FIRST + APPTHREADS_BG && native_workers[c-1].bg ? c - APPTHREADS_BG_FIRST + 1 : 0;
}
void appthreads_bg_class(unsigned slot, unsigned k) { if (slot < APPTHREADS_BG) __atomic_store_n(&native_workers[bg_index(slot)-1].bg_class, k, __ATOMIC_RELAXED); }
// From the loop itself: sleep until the deadline (or a wake), then carry on.
void appthreads_bg_sleep_until(uint64_t deadline_us) {
    unsigned c = appthreads_context();
    uint64_t now = appthreads_clock();
    if (deadline_us > now) {
        uint64_t irq = appthreads_irq_save();
        appthreads_wait_begin(c, now, deadline_us - now);
        appthreads_irq_restore(irq);
    }
    appthreads_relax();
}
void appthreads_bg_wake(unsigned slot) { if (slot < APPTHREADS_BG) appthreads_wake(bg_index(slot)); }
// From the loop itself: it ends with code (sys_exit, a fault, a stop it saw).
void appthreads_bg_end(int code) {
    unsigned slot = appthreads_bg_self() - 1;
    bg_exit_code[slot] = code;
    __atomic_store_n(&bg_ended[slot], 1, __ATOMIC_RELEASE);
    __atomic_store_n(&native_workers[bg_index(slot)-1].stop, 1, __ATOMIC_RELEASE);
    appthreads_relax();                                     // never picked again
    for (;;) __asm__ volatile("wfe");
}
int appthreads_bg_ended(unsigned slot, int *code) {
    if (slot >= APPTHREADS_BG || !__atomic_load_n(&bg_ended[slot], __ATOMIC_ACQUIRE)) return 0;
    if (code) *code = bg_exit_code[slot];
    return 1;
}
// Foreground: the loop stops for good (exit seen, park, eviction, migration).
// It is never picked again; once it is off the core its context is dropped.
// It only ever stops in its own code or at a kernel wait that yields
// (fgrelay, wreq: their owner_gone hooks release what it posted), so its
// program's memory can go right after this returns.
void appthreads_bg_stop(unsigned slot) {
    if (slot >= APPTHREADS_BG) return;
    struct native_worker *n = &native_workers[bg_index(slot)-1];
    __atomic_store_n(&n->stop, 1, __ATOMIC_RELEASE);
    uint64_t start = appthreads_clock();
    while (__atomic_load_n(&n->claimed, __ATOMIC_ACQUIRE)) {
        if (appthreads_clock() - start > 2000000) appthreads_fatal();
        __asm__ volatile("yield");
    }
    n->owner = 0;
    n->bg = 0;
    __atomic_store_n(&n->ready, 0, __ATOMIC_RELEASE);
}
// CPU time of a background loop, the slice it is in now included (the loop
// reads it around each tick: cpu_ticks alone only grows when it leaves the core).
uint64_t appthreads_bg_cpu_us(unsigned slot) {
    if (slot >= APPTHREADS_BG) return 0;
    unsigned c = bg_index(slot);
    uint64_t t = native_workers[c-1].cpu_ticks;
    struct scheduler_core *s = &schedulers[0];
    if (__atomic_load_n(&s->current, __ATOMIC_ACQUIRE) == c) {
        uint64_t e = s->entered, now = read_cntpct();
        if (__atomic_load_n(&s->current, __ATOMIC_ACQUIRE) == c && now > e) t += now - e;
    }
    return t * 1000000 / read_cntfrq();
}
void appthreads_finish(void) {
    struct native_worker *n = &native_workers[appthreads_context()-1];
    n->finished = 1;
    ctx_switch(&n->app, &schedulers[smp_core_id()-2].kernel);
    for (;;) __asm__ volatile("yield");
}
uint64_t appthreads_clock(void) {
    uint64_t ticks = read_cntpct(), frequency = read_cntfrq();
    return ticks / frequency * 1000000 + ticks % frequency * 1000000 / frequency;
}
void appthreads_relax(void) {
    unsigned c = appthreads_context();
    if (c && c <= APPTHREADS_CONTEXTS) {
        struct native_worker *n = &native_workers[c-1];
        __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
        ctx_switch(&n->app, &schedulers[smp_core_id()-2].kernel);
    } else
        __asm__ volatile("yield" ::: "memory");
}
void appthreads_wait_begin(unsigned index, uint64_t start, uint64_t timeout) {
    if (!index || index > APPTHREADS_CONTEXTS) return;
    struct native_worker *n = &native_workers[index-1];
    n->wait_start = start; n->wait_timeout = timeout;
    __atomic_store_n(&n->blocked, 1, __ATOMIC_RELEASE);
}
void appthreads_wake(unsigned index) {
    if (!index || index > APPTHREADS_CONTEXTS) return;
    __atomic_store_n(&native_workers[index-1].blocked, 0, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
}
void appthreads_poll(void) {
    // Main-context waits remain OS pause points. Workers never pump the
    // foreground input/event/loader globals.
    extern void appthreads_main_poll(void);
    appthreads_main_poll();
}
void appthreads_fatal(void) {
    // Emergency reset, without normal reboot's filesystem/foreground callbacks:
    // a hung or faulting worker may have interrupted those very subsystems.
    if(spin_trylock(L_LOG)) {
        char line[128];snprintf(line,sizeof(line),"worker emergency: context %u caller %llx\n",appthreads_context(),(unsigned long long)(uintptr_t)__builtin_return_address(0));
        klog_puts(line);spin_unlock(L_LOG);
    }
    pi_watchdog_emergency();
}

uint64_t appthreads_irq_save(void) {
    uint64_t flags;
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(flags) :: "memory");
    return flags;
}
void appthreads_irq_restore(uint64_t flags) {
    __asm__ volatile("msr daif, %0" :: "r"(flags) : "memory");
}
void appthreads_fault(void) {
    unsigned c = appthreads_context();
    if (c > PIN_THREAD_MAX_WORKERS && c <= APPTHREADS_CONTEXTS && native_workers[c-1].bg) {
        // A background program faulted on core 2: its loop ends here (it is
        // torn down on the foreground at the next present, bgsched.c). Its
        // stack is its own memory, not the kernel's: nothing to unwind.
        uint64_t elr; __asm__ volatile("mrs %0,elr_el2" : "=r"(elr));
        if (spin_trylock(L_LOG)) {
            char line[128]; snprintf(line, sizeof line, "background fault: context %u pc %llx: it ends\n", c, (unsigned long long)elr);
            klog_puts(line); spin_unlock(L_LOG);
        }
        appthreads_bg_end(-11);
    }
    if (c && c <= PIN_THREAD_MAX_WORKERS && native_workers[c-1].owner) {
        uint64_t esr,elr,far;
        __asm__ volatile("mrs %0,esr_el2; mrs %1,elr_el2; mrs %2,far_el2" : "=r"(esr),"=r"(elr),"=r"(far));
        if(spin_trylock(L_LOG)) {
            char line[160];snprintf(line,sizeof(line),"worker fault: context %u esr %llx pc %llx far %llx\n",c,(unsigned long long)esr,(unsigned long long)elr,(unsigned long long)far);
            klog_puts(line);klog_mark(KLOG_F_PANIC,appthreads_clock()/1000);spin_unlock(L_LOG);
        }
        appthreads_fatal();
    }
}
void appthreads_boot_probe(void) {
#if APP_THREADS_PROBE_BOOT
    // Isolated test builds only: exercise the installed minimal-ABI diagnostic
    // before trying to load a dashboard built for newer, unrelated ABI slots.
    extern int games_launch(const char *);
    extern void st_log(const char *, ...);
    static int attempted;
    if (attempted || !storage_mounted() || storage_installing()) return;
#if APP_THREADS_PROBE_BOOT >= 2
    // Capture builds wait for Wi-Fi firmware/DHCP to finish before entering
    // the diagnostic. Running it inside remote_poll would re-enter that loop.
    struct net_status ns;
    net_status(&ns);
    if (!ns.has_ip || !ns.ip) return;
    sysui_overlay_close();
#endif
    attempted = 1;
    int result = games_launch("org.pinstant.native-thread-probe");
    st_log("APPTHREADS boot probe returned %d (all workers retired)", result);
#endif
}
// media.c's session lock masks IRQs on the console (its host tests do not).
uint64_t media_irq_save(void) { return appthreads_irq_save(); }
void media_irq_restore(uint64_t f) { appthreads_irq_restore(f); }
// social.c's lock, likewise.
uint64_t social_irq_save(void) { return appthreads_irq_save(); }
void social_irq_restore(uint64_t f) { appthreads_irq_restore(f); }
