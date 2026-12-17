// fgrelay.c - see fgrelay.h. GPL-2.0-or-later.
#include "fgrelay.h"
#include "appthreads.h"
#include "pin_abi.h"
#include <stddef.h>

enum { R_FREE, R_CLAIMED, R_PENDING, R_RUNNING, R_DONE };
static struct slot {
    uint32_t state;
    unsigned ctx;
    struct prog *owner;
    fgrelay_fn fn;
    uint64_t a, b, c, d;
    int64_t result;
} slots[FGRELAY_SLOTS];

static struct slot *claim(void)
{
    for (;;) {
        for (unsigned i = 0; i < FGRELAY_SLOTS; i++) {
            uint32_t f = R_FREE;
            if (__atomic_compare_exchange_n(&slots[i].state, &f, R_CLAIMED, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                return &slots[i];
        }
        appthreads_relax();                         // all in use: let the others finish
    }
}

int64_t fgrelay_call(struct prog *owner, fgrelay_fn fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    if (!owner) return fn(a, b, c, d);
    unsigned ctx = appthreads_context();
    for (;;) {
        struct slot *s = claim();
        s->ctx = ctx; s->owner = owner; s->fn = fn; s->a = a; s->b = b; s->c = c; s->d = d;
        __atomic_store_n(&s->state, R_PENDING, __ATOMIC_RELEASE);
        for (;;) {
            uint32_t st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
            if (st == R_DONE) {
                int64_t r = s->result;
                __atomic_store_n(&s->state, R_FREE, __ATOMIC_RELEASE);
                return r;
            }
            if (st == R_PENDING && appthreads_lifecycle_pending()) {
                uint32_t p = R_PENDING;                // not started: take it back, then park or end
                if (__atomic_compare_exchange_n(&s->state, &p, R_FREE, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    appthreads_checkpoint();
                    break;                             // resumed: post it again
                }
                continue;
            }
            uint64_t irq = appthreads_irq_save();
            st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
            if (st == R_PENDING || st == R_RUNNING) appthreads_wait_begin(ctx, appthreads_clock(), 2000);
            appthreads_irq_restore(irq);
            appthreads_relax();
        }
    }
}

void fgrelay_run(void)
{
    for (unsigned i = 0; i < FGRELAY_SLOTS; i++) {
        struct slot *s = &slots[i];
        uint32_t p = R_PENDING;
        if (!__atomic_compare_exchange_n(&s->state, &p, R_RUNNING, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) continue;
        s->result = fgrelay_as(s->owner, s->fn, s->a, s->b, s->c, s->d);
        __atomic_store_n(&s->state, R_DONE, __ATOMIC_RELEASE);
        appthreads_wake(s->ctx);
    }
}

void fgrelay_owner_gone(struct prog *p)
{
    for (unsigned i = 0; i < FGRELAY_SLOTS; i++) {
        struct slot *s = &slots[i];
        uint32_t st = R_PENDING;
        if (s->owner != p) continue;
        if (__atomic_compare_exchange_n(&s->state, &st, R_RUNNING, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            s->result = PIN_E_ACCES;
            __atomic_store_n(&s->state, R_DONE, __ATOMIC_RELEASE);
            appthreads_wake(s->ctx);
        }
    }
}

// p's context is gone without waiting (a background loop stopped,
// bgsched.c): nobody will collect its calls, so free them. Foreground only.
void fgrelay_owner_dropped(struct prog *p)
{
    for (unsigned i = 0; i < FGRELAY_SLOTS; i++) {
        struct slot *s = &slots[i];
        uint32_t st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
        if (s->owner == p && (st == R_PENDING || st == R_DONE)) { s->owner = 0; __atomic_store_n(&s->state, R_FREE, __ATOMIC_RELEASE); }
    }
}

unsigned fgrelay_pending(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < FGRELAY_SLOTS; i++)
        n += __atomic_load_n(&slots[i].state, __ATOMIC_RELAXED) == R_PENDING;
    return n;
}

#ifndef FGRELAY_HOST
#include "loader_int.h"
// The foreground thread runs the call as its program, as a background tick did.
int64_t fgrelay_as(struct prog *owner, fgrelay_fn fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    struct prog *prev = cur;
    cur = owner;
    int64_t r = fn(a, b, c, d);
    cur = prev;
    return r;
}
#endif
