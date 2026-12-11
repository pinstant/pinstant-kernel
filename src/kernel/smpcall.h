// smpcall.h - the cross-core channels of SMP stage 2 (docs/smp.md, "IPC").
// GPL-2.0-or-later.
//
// 1. Call rings, one producer core and one consumer core each, no lock:
//      fg_calls  core 0 -> core 1: work that must run on the foreground
//                (remote launch/deploy/pointer, toasts, vinput), drained at
//                every pause point and in the foreground's idle loop;
//      os_calls  core 1 -> core 0: cold requests core 0 carries out (Wi-Fi
//                commands, jobs, the system-key flush, reboot), drained by
//                the chore loop.
//    A call is fn(arg, reply). The poster either forgets it (reply NULL) or
//    keeps a struct smp_reply and checks smp_reply_done() later (an HTTP
//    request stays pending), or waits with smp_reply_wait (WFE, timeout).
//    Never post from an IRQ handler; posting masks IRQs on the posting core
//    for the few stores it takes, so a core's kernel contexts can't interleave.
//
// 2. A seqlock for the chore status (core 0 writes, core 1 reads): see
//    chore.h. smp_seq_* are the primitives.
#ifndef SMPCALL_H
#define SMPCALL_H
#include <stdint.h>

#define SMP_RING_SLOTS 32           // a power of two

struct smp_reply {
    volatile uint32_t done;         // set (release) by the consumer after fn returns
    int32_t rc;
};
typedef void (*smp_fn)(void *arg, struct smp_reply *r);   // fn sets r->rc if r; done is set for it

struct smp_ring {
    volatile uint32_t head __attribute__((aligned(64)));   // producer only
    uint32_t posted, full;                                  // producer's counters
    volatile uint32_t tail __attribute__((aligned(64)));   // consumer only
    uint32_t ran;
    struct { smp_fn fn; void *arg; struct smp_reply *r; } slot[SMP_RING_SLOTS] __attribute__((aligned(64)));
    uint32_t producer, consumer;                            // the cores (checked when SPIN_CHECK)
};

extern struct smp_ring fg_calls;    // core 0 -> core 1
extern struct smp_ring os_calls;    // core 1 -> core 0

// 0 = posted, -1 = ring full (nothing posted). Wakes the consumer (SEV).
int  smp_post(struct smp_ring *q, smp_fn fn, void *arg, struct smp_reply *r);
// Runs up to `max` queued calls on the consumer's core; returns how many ran.
int  smp_drain(struct smp_ring *q, int max);
int  smp_ring_pending(const struct smp_ring *q);
// Runs fn on the ring's consumer core: directly when already there or when
// SMP isn't live (USE_SMP < 2: one core, nothing changes), else posts it.
// The hooks in other files use this, so single-core builds behave as today.
int  smp_call_on(struct smp_ring *q, smp_fn fn, void *arg, struct smp_reply *r);

static inline void smp_reply_init(struct smp_reply *r) { r->done = 0; r->rc = 0; }
static inline int  smp_reply_done(const struct smp_reply *r) { return __atomic_load_n(&r->done, __ATOMIC_ACQUIRE) != 0; }
// Waits (WFE) until done or `timeout_us` passes: 1 done, 0 timed out. The
// reply must stay valid until done even after a timeout (the consumer will
// still write it): keep it static or in the request that outlives the wait.
int  smp_reply_wait(struct smp_reply *r, uint32_t timeout_us);

// Seqlock: one writer. Write: b = smp_seq_write_begin(&s); ...; smp_seq_write_end(&s, b).
// Read: do { s0 = smp_seq_read_begin(&s); copy; } while (smp_seq_read_retry(&s, s0)).
static inline uint32_t smp_seq_write_begin(volatile uint32_t *seq)
{
    uint32_t b = *seq + 1;                                  // odd: writing
    __atomic_store_n(seq, b, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);                // the odd count before the data
    return b;
}
static inline void smp_seq_write_end(volatile uint32_t *seq, uint32_t b)
{
    __atomic_store_n(seq, b + 1, __ATOMIC_RELEASE);         // the data before the even count
}
static inline uint32_t smp_seq_read_begin(const volatile uint32_t *seq)
{
    uint32_t s;
    while ((s = __atomic_load_n(seq, __ATOMIC_ACQUIRE)) & 1) { }
    return s;
}
static inline int smp_seq_read_retry(const volatile uint32_t *seq, uint32_t s0)
{
    __atomic_thread_fence(__ATOMIC_ACQUIRE);                // the data reads before the re-check
    return __atomic_load_n(seq, __ATOMIC_RELAXED) != s0;
}

#endif
