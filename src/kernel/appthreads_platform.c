// Cooperative application contexts scheduled across two worker cores.
// GPL-2.0-or-later.
#include "appthreads.h"
#include "loader_int.h"
#include "loader.h"
#include "smp.h"
#include "spin.h"
#include "kernel.h"
#include "storage_int.h"
#include <string.h>
#include <stdio.h>
#include "klog.h"
#if APP_THREADS_PROBE_BOOT >= 2
#include "../net/net.h"
#include "sysui.h"
#endif

void ctx_switch(struct ctx *save, const struct ctx *load);
static struct native_worker {
    struct ctx app;
    struct prog *owner;
    uint32_t ready, finished, blocked;
    uint64_t wait_start, wait_timeout;
    uint64_t fpcr, fpsr;
} native_workers[PIN_THREAD_MAX_WORKERS];
static struct scheduler_core {
    struct ctx kernel;
    unsigned started, current;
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
    return core == 1 ? 0 : core >= 2 && schedulers[core-2].current ?
        schedulers[core-2].current : PIN_THREAD_MAX_WORKERS+1;
}
struct prog *appthreads_foreground(void) {
    return appthreads_context() == 0 && cur &&
        (cur->slot == SLOT_GAME || cur->slot == SLOT_SHELL || cur->slot == SLOT_SAVER) &&
        cur->state == PROG_RUNNING && loader_front(0) == cur->slot &&
        !loader_overlay_active() ? cur : 0;
}
static struct prog *calling_program(void) {
    unsigned c = appthreads_context();
    return c == 0 ? appthreads_foreground() : c <= PIN_THREAD_MAX_WORKERS ? native_workers[c-1].owner : 0;
}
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
static void schedule(unsigned cpu) {
    struct scheduler_core *s = &schedulers[cpu];
    // The EL2 event stream bounds idle sleep without needing an IRQ handler.
    uint64_t ctl;
    __asm__ volatile("mrs %0, cnthctl_el2" : "=r"(ctl));
    ctl = (ctl & ~0xF8ull) | ((uint64_t)12 << 4) | 4;
    __asm__ volatile("msr cnthctl_el2, %0; isb" :: "r"(ctl) : "memory");
    for (;;) {
        int ran = 0;
        for (unsigned i=cpu; i<PIN_THREAD_MAX_WORKERS; i+=2) {
            struct native_worker *n = &native_workers[i];
            if (!__atomic_load_n(&n->ready, __ATOMIC_ACQUIRE)) continue;
            if (__atomic_load_n(&n->blocked, __ATOMIC_ACQUIRE)) {
                if (n->wait_timeout == UINT64_MAX ||
                    appthreads_clock()-n->wait_start < n->wait_timeout) continue;
                __atomic_store_n(&n->blocked, 0, __ATOMIC_RELEASE);
            }
            ran = 1;
            s->current = i+1;
            uint64_t kernel_fpcr, kernel_fpsr;
            __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(kernel_fpcr), "=r"(kernel_fpsr));
            __asm__ volatile("msr fpcr, %0; msr fpsr, %1; isb" :: "r"(n->fpcr), "r"(n->fpsr) : "memory");
            // Pair with the loader's broadcast I-cache invalidation before
            // executing a newly loaded (or restored) program on this PE.
            __asm__ volatile("isb" ::: "memory");
            uint64_t entered = read_cntpct();
            ctx_switch(&s->kernel, &n->app);
            __atomic_store_n(&worker_run_ticks[cpu], worker_run_ticks[cpu] + (read_cntpct() - entered), __ATOMIC_RELAXED);
            __asm__ volatile("msr fpcr, %0; msr fpsr, %1; isb" :: "r"(kernel_fpcr), "r"(kernel_fpsr) : "memory");
            s->current = 0;
            if (n->finished) {
                n->owner = 0;
                __atomic_store_n(&n->ready, 0, __ATOMIC_RELEASE);
                // No instruction after this publication touches the app stack.
                appthreads_retired(i+1);
            }
        }
        if (!ran) __asm__ volatile("wfe" ::: "memory");
    }
}
static void run_one(void) { schedule(0); }
static void run_two(void) { schedule(1); }
int appthreads_launch(unsigned index, void *stack, uint64_t size) {
    unsigned cpu = (index-1) % 2;
    struct scheduler_core *s = &schedulers[cpu];
    if (!s->started) {
        if (smp_run_on(cpu+2, cpu == 0 ? run_one : run_two)) return PIN_E_BUSY;
        s->started = 1;
    }
    struct native_worker *n = &native_workers[index-1];
    memset(&n->app, 0, sizeof(n->app));
    n->owner = appthreads_foreground();
    n->app.x[0] = index; // x19 -> trampoline's argument
    n->app.x[11] = (uint64_t)(uintptr_t)appthreads_trampoline;
    n->app.sp = (uint64_t)(uintptr_t)stack + size;
    n->finished = 0;
    __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
    n->blocked = 0;
    __atomic_store_n(&n->ready, 1, __ATOMIC_RELEASE);
    __asm__ volatile("sev" ::: "memory");
    return 0;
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
    if (c && c <= PIN_THREAD_MAX_WORKERS) {
        struct native_worker *n = &native_workers[c-1];
        __asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));
        ctx_switch(&n->app, &schedulers[smp_core_id()-2].kernel);
    } else
        __asm__ volatile("yield" ::: "memory");
}
void appthreads_wait_begin(unsigned index, uint64_t start, uint64_t timeout) {
    if (!index || index > PIN_THREAD_MAX_WORKERS) return;
    struct native_worker *n = &native_workers[index-1];
    n->wait_start = start; n->wait_timeout = timeout;
    __atomic_store_n(&n->blocked, 1, __ATOMIC_RELEASE);
}
void appthreads_wake(unsigned index) {
    if (!index || index > PIN_THREAD_MAX_WORKERS) return;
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
