// fgwork.h - cancellation-safe foreground calls. GPL-2.0-or-later.
#ifndef FGWORK_H
#define FGWORK_H
#include "smpcall.h"
struct fgwork;
typedef void (*fgwork_fn)(struct fgwork *work, void *arg);
struct fgwork {
    struct smp_reply reply;
    volatile uint32_t state;
    fgwork_fn fn;
    void *arg;
};
enum { FGWORK_IDLE, FGWORK_QUEUED, FGWORK_RUNNING, FGWORK_DONE, FGWORK_CANCELLED };
// The request and arg must survive until fgwork_done(), including after a
// timeout/disconnect/cancel. The ring still owns their addresses until drained.
// 0 posted, -1 full. Direct on the foreground or before SMP becomes live.
int fgwork_post(struct fgwork *w, fgwork_fn fn, void *arg);
// 1 cancelled before execution; 0 already running/done (cannot undo effects).
int fgwork_cancel(struct fgwork *w);
int fgwork_done(const struct fgwork *w);
#endif
