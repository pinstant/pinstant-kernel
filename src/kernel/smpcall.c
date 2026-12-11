// smpcall.c - cross-core call rings (smpcall.h, docs/smp.md "IPC"). GPL-2.0-or-later.
#include <stdint.h>
#include "smpcall.h"
#include "spin.h"

struct smp_ring fg_calls = { .producer = 0, .consumer = 1 };
struct smp_ring os_calls = { .producer = 1, .consumer = 0 };

#ifdef HOST
#include <time.h>
static inline uint64_t now_us(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000;
}
static inline void cpu_wait(void) { }
static inline void cpu_sev(void) { }
static inline uint64_t irq_save(void) { return 0; }
static inline void irq_restore(uint64_t d) { (void)d; }
#else
#include "kernel.h"
static inline uint64_t now_us(void) { return read_cntpct() * 1000000 / read_cntfrq(); }
static inline void cpu_wait(void) { __asm__ volatile("wfe" ::: "memory"); }   // the event stream bounds it
static inline void cpu_sev(void) { __asm__ volatile("sev" ::: "memory"); }
static inline uint64_t irq_save(void)
{
    uint64_t d;
    __asm__ volatile("mrs %0, daif; msr daifset, #2" : "=r"(d) :: "memory");
    return d;
}
static inline void irq_restore(uint64_t d) { __asm__ volatile("msr daif, %0" :: "r"(d) : "memory"); }
#endif

int smp_post(struct smp_ring *q, smp_fn fn, void *arg, struct smp_reply *r)
{
    assert_core(q->producer, "smp_post");
    uint64_t d = irq_save();
    uint32_t h = q->head;
    if (h - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE) >= SMP_RING_SLOTS) {   // slot reuse after the consumer let go
        q->full++;
        irq_restore(d);
        return -1;
    }
    if (r) smp_reply_init(r);
    q->slot[h & (SMP_RING_SLOTS - 1)].fn = fn;
    q->slot[h & (SMP_RING_SLOTS - 1)].arg = arg;
    q->slot[h & (SMP_RING_SLOTS - 1)].r = r;
    __atomic_store_n(&q->head, h + 1, __ATOMIC_RELEASE);                    // the slot before the head
    q->posted++;
    irq_restore(d);
    cpu_sev();
    return 0;
}

int smp_drain(struct smp_ring *q, int max)
{
    assert_core(q->consumer, "smp_drain");
    int n = 0;
    uint32_t t = q->tail;
    while (n < max && t != __atomic_load_n(&q->head, __ATOMIC_ACQUIRE)) {
        smp_fn fn = q->slot[t & (SMP_RING_SLOTS - 1)].fn;
        void *arg = q->slot[t & (SMP_RING_SLOTS - 1)].arg;
        struct smp_reply *r = q->slot[t & (SMP_RING_SLOTS - 1)].r;
        __atomic_store_n(&q->tail, ++t, __ATOMIC_RELEASE);                  // the slot is free once copied
        fn(arg, r);
        if (r) {
            __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
            cpu_sev();
        }
        q->ran++;
        n++;
    }
    return n;
}

int smp_call_on(struct smp_ring *q, smp_fn fn, void *arg, struct smp_reply *r)
{
    if (!spin_live || smp_core_id() == q->consumer) {
        if (r) smp_reply_init(r);
        fn(arg, r);
        if (r) __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
        return 0;
    }
    return smp_post(q, fn, arg, r);
}

int smp_ring_pending(const struct smp_ring *q)
{
    return (int)(__atomic_load_n(&q->head, __ATOMIC_ACQUIRE) - __atomic_load_n(&q->tail, __ATOMIC_ACQUIRE));
}

int smp_reply_wait(struct smp_reply *r, uint32_t timeout_us)
{
    uint64_t t0 = now_us();
    while (!smp_reply_done(r)) {
        if (now_us() - t0 >= timeout_us) return 0;
        cpu_wait();
    }
    return 1;
}
