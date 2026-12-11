// fgwork.c - foreground request lifetime/timeout primitive. GPL-2.0-or-later.
#include "fgwork.h"
static void invoke(void *arg, struct smp_reply *reply)
{
    struct fgwork *w = arg;
    uint32_t queued = FGWORK_QUEUED;
    if (__atomic_compare_exchange_n(&w->state, &queued, FGWORK_RUNNING, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        w->fn(w, w->arg);
        __atomic_store_n(&w->state, FGWORK_DONE, __ATOMIC_RELEASE);
    }
    if (reply) reply->rc = 0;
}
int fgwork_post(struct fgwork *w, fgwork_fn fn, void *arg)
{
    w->fn = fn; w->arg = arg;
    __atomic_store_n(&w->state, FGWORK_QUEUED, __ATOMIC_RELEASE);
    if (smp_call_on(&fg_calls, invoke, w, &w->reply) < 0) {
        __atomic_store_n(&w->state, FGWORK_IDLE, __ATOMIC_RELEASE);
        return -1;
    }
    return 0;
}
int fgwork_cancel(struct fgwork *w)
{
    uint32_t queued = FGWORK_QUEUED;
    return __atomic_compare_exchange_n(&w->state, &queued, FGWORK_CANCELLED, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
int fgwork_done(const struct fgwork *w) { return smp_reply_done(&w->reply); }
