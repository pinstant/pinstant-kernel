// spin.c - spinlocks for SMP stage 2 (spin.h, docs/smp.md). GPL-2.0-or-later.
#include <stdint.h>
#include <stdio.h>
#include "spin.h"

struct spin spin_locks[SPIN_N] = {
    [SPIN_FG]   = { .rank = SPIN_FG,   .name = "fg" },
    [SPIN_NET]  = { .rank = SPIN_NET,  .name = "net" },
    [SPIN_FS]   = { .rank = SPIN_FS,   .name = "fs" },
    [SPIN_USB]  = { .rank = SPIN_USB,  .name = "usb" },
    [SPIN_AUD]  = { .rank = SPIN_AUD,  .name = "aud" },
    [SPIN_GPU]  = { .rank = SPIN_GPU,  .name = "gpu" },
    [SPIN_GRES] = { .rank = SPIN_GRES, .name = "gres" },
    [SPIN_MBOX] = { .rank = SPIN_MBOX, .name = "mbox" },
    [SPIN_HEAP] = { .rank = SPIN_HEAP, .name = "heap" },
    [SPIN_LOG]  = { .rank = SPIN_LOG,  .name = "log" },
};
volatile uint32_t spin_live;
volatile uint32_t spin_fg_core = 1;
uint32_t spin_violations;

// Per core: the ranks it holds (bit per rank) and the recursion depth per
// lock. Only the owning core touches its own line.
static struct { uint32_t held; uint8_t depth[SPIN_N]; } __attribute__((aligned(64))) per[SPIN_CORES];

#ifdef HOST
#include <time.h>
_Thread_local uint32_t spin_host_core;
static inline uint64_t now_ticks(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint32_t ticks_to_us(uint64_t t) { return (uint32_t)(t / 1000); }
static inline void cpu_relax(void) { }
static inline void cpu_sev(void) { }
static inline uint64_t irq_save(void) { return 0; }
static inline void irq_restore(uint64_t d) { (void)d; }
static inline int try_take(volatile uint32_t *v, uint32_t me)
{
    uint32_t z = 0;
    return __atomic_compare_exchange_n(v, &z, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static inline void give(volatile uint32_t *v) { __atomic_store_n(v, 0, __ATOMIC_RELEASE); }
static inline uint32_t peek(const volatile uint32_t *v) { return __atomic_load_n(v, __ATOMIC_RELAXED); }
#else
#include "kernel.h"
static inline uint64_t now_ticks(void) { return read_cntpct(); }
static inline uint32_t ticks_to_us(uint64_t t) { return (uint32_t)(t * 1000000 / read_cntfrq()); }
static inline void cpu_relax(void) { __asm__ volatile("wfe" ::: "memory"); }
static inline void cpu_sev(void) { __asm__ volatile("sev" ::: "memory"); }
static inline uint64_t irq_save(void)
{
    uint64_t d;
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(d) :: "memory");
    return d;
}
static inline void irq_restore(uint64_t d) { __asm__ volatile("msr daif, %0" :: "r"(d) : "memory"); }
// LDAXR/STXR by hand: no LSE on the A72, and no outline-atomics helpers
// whichever toolchain (zig's linux target, or clang's bare-metal one) builds this.
static inline int try_take(volatile uint32_t *v, uint32_t me)
{
    uint32_t old, fail;
    __asm__ volatile(
        "1: ldaxr %w0, [%2]\n"
        "   cbnz  %w0, 2f\n"
        "   stxr  %w1, %w3, [%2]\n"
        "   cbnz  %w1, 1b\n"
        "   b     3f\n"
        "2: clrex\n"
        "3:\n"
        : "=&r"(old), "=&r"(fail) : "r"(v), "r"(me) : "memory");
    return old == 0;
}
static inline void give(volatile uint32_t *v) { __asm__ volatile("stlr wzr, [%0]" :: "r"(v) : "memory"); }
static inline uint32_t peek(const volatile uint32_t *v) { return *v; }
#endif

void spin_go_live(void)
{
    __atomic_store_n(&spin_live, 1, __ATOMIC_RELEASE);
}

static void violation(void) { __atomic_add_fetch(&spin_violations, 1, __ATOMIC_RELAXED); }

// 1 = carry on and take it, 0 = recursion (counted, nothing taken).
static int check_order(struct spin *l, uint32_t c)
{
    if (peek(&l->v) == c + 1) {                 // recursion: would deadlock
        violation();
        per[c].depth[l->rank]++;
        return 0;
    }
    if (per[c].held >> l->rank) violation();   // holds this rank or a later one
    return 1;
}

static void taken(struct spin *l, uint32_t c)
{
    per[c].held |= 1u << l->rank;
    l->t0 = now_ticks();
    l->taken++;
}

uint64_t spin_fg_idle_us(const struct spin *l)
{
    uint64_t t = l->fg_t, n = now_ticks();
    if (!t) return ~0ull;                       // never waited
    if (n <= t) return 0;
    if (n - t >= (1ull << 32)) return ~0ull;    // over a minute (ticks_to_us would overflow)
    return ticks_to_us(n - t);
}

void spin_lock(struct spin *l)
{
    if (!spin_live) return;
    uint32_t c = smp_core_id();
    if (!check_order(l, c)) return;
    if (!try_take(&l->v, c + 1)) {
        int fg = c == spin_fg_core;
        if (fg) { l->fg_t = now_ticks(); __atomic_store_n(&l->fg_waiting, 1, __ATOMIC_RELEASE); }
        while (!try_take(&l->v, c + 1))
            while (peek(&l->v)) cpu_relax();    // WFE until the holder's SEV (or the event stream)
        if (fg) __atomic_store_n(&l->fg_waiting, 0, __ATOMIC_RELEASE);
    }
    taken(l, c);
}

int spin_lock_for(struct spin *l, uint32_t us)
{
    if (!spin_live) return 1;
    uint32_t c = smp_core_id();
    if (!check_order(l, c)) return 1;           // recursion: counted, the inner half is a no-op
    uint64_t t0 = now_ticks();
    while (!try_take(&l->v, c + 1)) {
        while (peek(&l->v)) {
            if (ticks_to_us(now_ticks() - t0) >= us) return 0;
            cpu_relax();
        }
    }
    taken(l, c);
    return 1;
}

int spin_trylock(struct spin *l)
{
    if (!spin_live) return 1;
    uint32_t c = smp_core_id();
    if (peek(&l->v) == c + 1) { violation(); return 0; }
    if (!try_take(&l->v, c + 1)) return 0;
    if (per[c].held >> l->rank) violation();
    taken(l, c);
    return 1;
}

void spin_unlock(struct spin *l)
{
    if (!spin_live) return;
    uint32_t c = smp_core_id();
    if (per[c].depth[l->rank]) { per[c].depth[l->rank]--; return; }   // the inner half of a recursion
    if (peek(&l->v) != c + 1) { violation(); return; }                 // not ours
    uint32_t us = ticks_to_us(now_ticks() - l->t0);
    if (us > l->max_us) l->max_us = us;
    if (us > SPIN_SLOW_US) l->slow++;
    per[c].held &= ~(1u << l->rank);
    give(&l->v);
    cpu_sev();
}

uint64_t spin_irq_save(void) { return irq_save(); }
void spin_irq_restore(uint64_t daif) { irq_restore(daif); }

uint64_t spin_lock_irqsave(struct spin *l)
{
    uint64_t d = irq_save();
    spin_lock(l);
    return d;
}

void spin_unlock_irqrestore(struct spin *l, uint64_t daif)
{
    spin_unlock(l);
    irq_restore(daif);
}

int spin_held_by_me(const struct spin *l)
{
    if (!spin_live) return 1;
    return peek(&l->v) == smp_core_id() + 1;
}

// Force-close of a program stopped inside kernel code on `core` (watch.c):
// the core is stopped, so nothing it held can still be in use. The teardown
// resets what the call left half-way (docs/smp-design.md).
int spin_release_core(uint32_t core)
{
    if (!spin_live || core >= SPIN_CORES) return 0;
    int n = 0;
    for (int i = 0; i < SPIN_N; i++)
        if (peek(&spin_locks[i].v) == core + 1) {
            give(&spin_locks[i].v);
            n++;
        }
    per[core].held = 0;
    for (int i = 0; i < SPIN_N; i++) per[core].depth[i] = 0;
    if (n) cpu_sev();
    return n;
}

int spin_json(char *out, int n)
{
    int k = snprintf(out, n, "{");
    for (int i = 0; i < SPIN_N && k < n; i++)
        k += snprintf(out + k, n - k, "\"%s\":{\"taken\":%u,\"max_us\":%u,\"slow\":%u},",
                      spin_locks[i].name, spin_locks[i].taken, spin_locks[i].max_us, spin_locks[i].slow);
    if (k < n) k += snprintf(out + k, n - k, "\"violations\":%u}", spin_violations);
    return k < n ? k : n - 1;
}

#ifndef HOST
// The kernel libc's heap (src/libc/stdlib.c weak hooks): L_HEAP, IRQs masked.
unsigned long libc_heap_lock(void) { return spin_lock_irqsave(L_HEAP); }
void libc_heap_unlock(unsigned long s) { spin_unlock_irqrestore(L_HEAP, s); }
#endif

#ifdef SPIN_CHECK
void spin_wrong_core(const char *what, uint32_t want)
{
    (void)what; (void)want;
    violation();
}
#endif
