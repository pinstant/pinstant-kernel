// Cooperative application workers for every program. GPL-2.0-or-later.
#include "appthreads.h"
#include "pin_abi.h"
#include <stddef.h>
#include <string.h>

// Per-program worker sets: every program in front (game, dashboard, app,
// screensaver) may have workers at once, and a game running under the
// dashboard keeps its own. Each program has its own pause/cancel state, main
// TLS, core request and main-call dispatch; pausing or stopping one touches
// only its workers. The contexts (1..PIN_THREAD_MAX_WORKERS) are a console
// pool, at most APPTHREADS_PER_PROGRAM per program.
enum { FREE, RUNNING, DONE };
struct waiter { volatile uint32_t *word; uint32_t woken,gpu; };
struct owner {
    struct prog *p;
    uint32_t pause_request, pause_generation, cancel_request;
    uint32_t worker_cores;          // 1 = core 2 only, 2 = may spill onto core 3
    uint32_t quiesce;               // it stops its workers on SUSPENDING (pin_threads_quiesce)
    unsigned dispatching;           // inside one of its main_call callbacks
    void *main_tls;
    struct waiter main_wait;        // its main context's word wait
};
struct worker {
    uint32_t state, parked;
    uint64_t handle;
    struct pin_thread_desc desc;
    void *tls;
    int result;
    struct owner *o;
};
static struct worker workers[PIN_THREAD_MAX_WORKERS];
static struct owner owners[APPTHREADS_OWNERS];
static uint64_t generation;
static uint32_t wait_lock;
static struct waiter waiters[PIN_THREAD_MAX_WORKERS+1];   // [0] unused: mains wait in their owner
static uint64_t gpu_epoch;
enum { CALL_FREE, CALL_PENDING, CALL_EXECUTING, CALL_COMPLETE };
static struct main_request {
    uint32_t state;
    int64_t (*callback)(void *);
    void *arg;
    int64_t result;
} main_requests[PIN_THREAD_MAX_WORKERS];
static struct owner *owner_of(const struct prog *p) {
    if (!p) return NULL;
    for (unsigned i=0; i<APPTHREADS_OWNERS; i++) if (owners[i].p == p) return &owners[i];
    return NULL;
}
int appthreads_main_call_active(const struct prog *p) {
    struct owner *o = owner_of(p);
    return o && o->dispatching && appthreads_context() == 0;
}
static uint64_t loading_generation,loading_handle,loading_worker,loading_pulse,loading_started;
static struct pin_loading_status loading;
static struct owner *loading_owner;

static uint64_t lock_waiters(void) {
    uint64_t irq = appthreads_irq_save();
    while (__atomic_exchange_n(&wait_lock, 1, __ATOMIC_ACQUIRE)) appthreads_relax();
    return irq;
}
static void unlock_waiters(uint64_t irq) {
    __atomic_store_n(&wait_lock, 0, __ATOMIC_RELEASE);
    appthreads_irq_restore(irq);
}
static struct waiter *waiter(struct owner *o, unsigned c) { return c ? &waiters[c] : &o->main_wait; }
// A program gets a worker set on first use from its main context: the one
// in front (game, dashboard, screensaver/modal app, microapp), or a game
// running under the dashboard. Background microapps (bgsched.c, timer-
// preempted slices) have no main context here and get PIN_E_ACCES.
static struct owner *bind_owner(int *error) {
    *error = 0;
    if (!appthreads_available()) { *error = PIN_E_NOSYS; return NULL; }
    struct prog *p = appthreads_caller();
    struct owner *o = owner_of(p);
    if (o) return o;
    if (!p) { *error = PIN_E_ACCES; return NULL; }
    for (unsigned i=0; i<APPTHREADS_OWNERS; i++)
        if (!owners[i].p) {
            o = &owners[i];
            memset(o, 0, sizeof(*o));
            o->p = p;
            o->worker_cores = appthreads_default_cores(p);
            return o;
        }
    *error = PIN_E_BUSY;
    return NULL;
}
#define BIND(o) int bind_error_; struct owner *o = bind_owner(&bind_error_); if (!o) return bind_error_
uint32_t appthreads_worker_cores(const struct prog *p) {
    struct owner *o = owner_of(p);
    return o ? o->worker_cores : appthreads_default_cores(p);
}
static int core_request(const struct pin_thread_desc *d, uint64_t *granted) {
    uint32_t want = d->flags & ~PIN_THREAD_DESC_CORES;
    if (want < 1 || want > 2 || d->entry || d->stack || d->stack_size) return PIN_E_INVAL;
    BIND(o);
    o->worker_cores = want;
    *granted = want;
    return 0;
}
// Opt-in to suspend with workers: on SUSPENDING the program joins its
// workers, and the loader freezes it once none are left (loader.c).
static int quiesce_request(const struct pin_thread_desc *d, uint64_t *granted) {
    uint32_t on = d->flags & ~PIN_THREAD_DESC_QUIESCE;
    if (on > 1 || d->entry || d->stack || d->stack_size) return PIN_E_INVAL;
    BIND(o);
    o->quiesce = on;
    *granted = on;
    return 0;
}
// The calling context's worker set, or NULL.
static struct owner *caller_owner(void) {
    unsigned c = appthreads_context();
    if (c > PIN_THREAD_MAX_WORKERS) return NULL;
    if (!c) return owner_of(appthreads_caller());
    struct worker *w = &workers[c-1];
    return __atomic_load_n(&w->state, __ATOMIC_ACQUIRE) == RUNNING ? w->o : NULL;
}
static int caller(void) { return caller_owner() ? 0 : PIN_E_ACCES; }
static void clear_waiter(unsigned c) {
    uint64_t irq = lock_waiters();
    waiters[c].word = NULL;
    waiters[c].woken = 0;
    waiters[c].gpu = 0;
    unlock_waiters(irq);
}
void wreq_context_gone(unsigned ctx) __attribute__((weak)); // wreq.c: its worker requests go with it
static void worker_exit(int result) {
    unsigned c = appthreads_context();
    if (!c || c > PIN_THREAD_MAX_WORKERS) appthreads_fatal();
    if (wreq_context_gone) wreq_context_gone(c);
    clear_waiter(c);
    __atomic_store_n(&main_requests[c-1].state, CALL_FREE, __ATOMIC_RELEASE);
    workers[c-1].result = result;
    appthreads_finish(); // DONE is published only after leaving the app stack
}
static int checkpoint(void) {
    struct owner *o = caller_owner();
    if (!o) return PIN_E_ACCES;
    unsigned c = appthreads_context();
    if (!c) { appthreads_poll(); return 0; }
    struct worker *w = &workers[c-1];
    if (__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE)) worker_exit(-9);
    uint32_t epoch;
    while ((epoch=__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE)) != 0) {
        __atomic_store_n(&w->parked, epoch, __ATOMIC_RELEASE);
        while (__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) == epoch &&
               !__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE)) {
            uint64_t irq = lock_waiters();
            if (__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) == epoch &&
                !__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE))
                appthreads_wait_begin(c, 0, UINT64_MAX);
            unlock_waiters(irq);
            appthreads_relax();
        }
        if (__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE)) worker_exit(-9);
    }
    __atomic_store_n(&w->parked, 0, __ATOMIC_RELEASE);
    uint64_t pulse_irq=lock_waiters();
    if(loading.state==PIN_LOADING_RUNNING && loading_worker==w->handle)loading_pulse=appthreads_clock();
    unlock_waiters(pulse_irq);
    appthreads_relax(); // yield this context to another runnable worker
    return 0;
}
// The lifecycle checkpoint for other worker-side kernel waits (wreq.c).
int appthreads_checkpoint(void) { return checkpoint(); }
// A pause or stop is waiting for the caller's program (fgrelay.c withdraws
// a call it posted before it parks at the checkpoint).
int appthreads_lifecycle_pending(void) {
    struct owner *o = caller_owner();
    return o && (__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) || __atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE));
}
static int query(struct pin_thread_caps *caps) {
    if (!appthreads_available()) return PIN_E_NOSYS;
    if (!caps || !appthreads_range(caps, sizeof(*caps), 0) || caps->size != sizeof(*caps))
        return PIN_E_INVAL;
    *caps = (struct pin_thread_caps){sizeof(*caps), PIN_THREAD_MULTIPLEXED | PIN_THREAD_CONTEXT_INDEX | PIN_THREAD_MAIN_CALL | PIN_THREAD_GPU_ASYNC | PIN_THREAD_GPU_WAIT | PIN_THREAD_CORE_REQUEST | PIN_THREAD_MAIN_CALL_DISPLAY | PIN_THREAD_GPU_CSD | PIN_THREAD_QUIESCE |
        PIN_THREAD_COOPERATIVE | PIN_THREAD_EXPLICIT_TLS, APPTHREADS_PER_PROGRAM, 16, 16384};
    return 0;
}
static int create(const struct pin_thread_desc *d, uint64_t *handle) {
    if (appthreads_context()) return PIN_E_ACCES;
    if (!d || !handle || !appthreads_range(d, sizeof(*d), 0) ||
        !appthreads_range(handle, sizeof(*handle), 0)) return PIN_E_INVAL;
    struct pin_thread_desc copy = *d;
    if (copy.size == sizeof(copy) && (copy.flags & PIN_THREAD_DESC_CORES)) return core_request(&copy, handle);
    if (copy.size == sizeof(copy) && (copy.flags & PIN_THREAD_DESC_QUIESCE)) return quiesce_request(&copy, handle);
    if (copy.size != sizeof(copy) || copy.flags || !copy.entry ||
        !appthreads_range((const void *)(uintptr_t)copy.entry, 4, 1) ||
        !copy.stack || ((uintptr_t)copy.stack & 15) || (copy.stack_size & 15) ||
        copy.stack_size < 16384 || !appthreads_range(copy.stack, copy.stack_size, 2))
        return PIN_E_INVAL;
    BIND(o);
    unsigned free_slot = PIN_THREAD_MAX_WORKERS, mine = 0;
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++) {
        struct worker *w = &workers[i];
        if (__atomic_load_n(&w->state, __ATOMIC_ACQUIRE) == FREE) {
            if (free_slot == PIN_THREAD_MAX_WORKERS) free_slot = i;
        } else {
            if (w->o == o) mine++;
            uintptr_t a = (uintptr_t)copy.stack, b = (uintptr_t)w->desc.stack;
            if (a < b + w->desc.stack_size && b < a + copy.stack_size) return PIN_E_INVAL;
        }
    }
    if (free_slot == PIN_THREAD_MAX_WORKERS || mine >= APPTHREADS_PER_PROGRAM) return PIN_E_BUSY;
    if (generation == UINT64_MAX) return PIN_E_BUSY;
    struct worker *w = &workers[free_slot];
    // The watcher must not observe RUNNING before the context is runnable.
    uint64_t irq = appthreads_irq_save();
    w->desc = copy; w->tls = copy.tls; w->handle = ++generation;
    w->result = 0; w->parked = 0; w->o = o;
    __atomic_store_n(&main_requests[free_slot].state, CALL_FREE, __ATOMIC_RELEASE);
    __atomic_store_n(&w->state, RUNNING, __ATOMIC_RELEASE);
    int r = appthreads_launch(free_slot+1, o->p, copy.stack, copy.stack_size);
    if (r) {
        __atomic_store_n(&w->state, FREE, __ATOMIC_RELEASE);
        appthreads_irq_restore(irq);
        return r;
    }
    *handle = w->handle;
    appthreads_irq_restore(irq);
    return 0;
}
static int join(uint64_t handle, int *result, uint64_t timeout) {
    struct owner *o = caller_owner();
    if (appthreads_context() || !o) return PIN_E_ACCES;
    if (result && !appthreads_range(result, sizeof(*result), 0)) return PIN_E_INVAL;
    struct worker *w = NULL;
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++)
        if (__atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) != FREE &&
            workers[i].handle == handle && workers[i].o == o) w = &workers[i];
    if (!w) return PIN_E_NOENT;
    uint64_t start = appthreads_clock();
    while (__atomic_load_n(&w->state, __ATOMIC_ACQUIRE) != DONE) {
        if (timeout != UINT64_MAX && appthreads_clock() - start >= timeout) return PIN_E_TIMEDOUT;
        appthreads_poll(); appthreads_relax();
    }
    if (result) *result = w->result;
    __atomic_store_n(&w->state, FREE, __ATOMIC_RELEASE);
    return 0;
}
static uint64_t current(void) {
    if (caller()) return 0;
    unsigned c = appthreads_context();
    return c ? workers[c-1].handle : 0;
}
// A dense slot for SDK caches: the console's context number. Every program's
// contexts are 1..PIN_THREAD_MAX_WORKERS, so per-program arrays of that size
// stay valid.
static uint32_t context_index(void) {
    if (!appthreads_context()) return appthreads_caller() ? 0 : UINT32_MAX;
    return caller() ? UINT32_MAX : appthreads_context();
}
static int tls_set(void *value) {
    unsigned c = appthreads_context();
    struct owner *o;
    if (!c) { int e; o = bind_owner(&e); if (!o) return e; }
    else if (!(o = caller_owner())) return PIN_E_ACCES;
    if (c) workers[c-1].tls = value; else o->main_tls = value;
    return 0;
}
static void *tls_get(void) {
    struct owner *o = caller_owner();
    if (!o) return NULL;
    unsigned c = appthreads_context();
    return c ? workers[c-1].tls : o->main_tls;
}
void appthreads_dispatch(void) {
    if (appthreads_context()) return;
    struct owner *o = owner_of(appthreads_caller());
    if (!o || o->dispatching ||
        __atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE)) return;
    o->dispatching = 1;
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++) {
        if (workers[i].o != o) continue;
        struct main_request *r = &main_requests[i];
        uint32_t pending = CALL_PENDING;
        if (!__atomic_compare_exchange_n(&r->state, &pending, CALL_EXECUTING, 0,
                                          __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        int64_t result = r->callback(r->arg);
        uint64_t irq = lock_waiters();
        r->result = result;
        __atomic_store_n(&r->state, CALL_COMPLETE, __ATOMIC_RELEASE);
        appthreads_wake(i+1);
        unlock_waiters(irq);
    }
    o->dispatching = 0;
}
static int main_call(int64_t (*callback)(void *), void *arg, int64_t *result) {
    unsigned c = appthreads_context();
    struct owner *o;
    if (!c) { int e; o = bind_owner(&e); if (!o) return e; }
    else if (!(o = caller_owner())) return PIN_E_ACCES;
    if (!callback || !appthreads_range((const void *)(uintptr_t)callback, 4, 1) ||
        (arg && !appthreads_range(arg, 1, 0)) || !result ||
        !appthreads_range(result, sizeof(*result), 0)) return PIN_E_INVAL;
    if (!c) {
        if (o->dispatching) return PIN_E_BUSY;
        o->dispatching = 1;
        *result = callback(arg);
        o->dispatching = 0;
        return 0;
    }
    struct main_request *r = &main_requests[c-1];
    if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != CALL_FREE) return PIN_E_BUSY;
    r->callback = callback; r->arg = arg;
    __atomic_store_n(&r->state, CALL_PENDING, __ATOMIC_RELEASE);
    for (;;) {
        checkpoint(); // cancellation retires the request before app memory is freed
        uint64_t irq = lock_waiters();
        if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == CALL_COMPLETE) {
            *result = r->result;
            __atomic_store_n(&r->state, CALL_FREE, __ATOMIC_RELEASE);
            unlock_waiters(irq);
            return 0;
        }
        if (!__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE))
            appthreads_wait_begin(c, 0, UINT64_MAX);
        unlock_waiters(irq);
        appthreads_relax();
    }
}
static int wait_word(volatile uint32_t *word, uint32_t expected, uint64_t timeout) {
    unsigned c = appthreads_context();
    struct owner *o;
    if (!c) { int e; o = bind_owner(&e); if (!o) return e; }
    else if (!(o = caller_owner())) return PIN_E_ACCES;
    if (!word || ((uintptr_t)word & 3) || !appthreads_range((const void *)word, 4, 0)) return PIN_E_INVAL;
    struct waiter *me = waiter(o, c);
    uint64_t start = appthreads_clock();
    uint64_t irq = lock_waiters();
    if (__atomic_load_n(word, __ATOMIC_ACQUIRE) != expected) { unlock_waiters(irq); return PIN_E_AGAIN; }
    me->word = word; me->woken = 0;
    unlock_waiters(irq);
    int r;
    for (;;) {
        checkpoint();
        if (__atomic_load_n(&me->woken, __ATOMIC_ACQUIRE)) { r = 0; break; }
        if (timeout != UINT64_MAX && appthreads_clock() - start >= timeout) { r = PIN_E_TIMEDOUT; break; }
        irq = lock_waiters();
        if (!__atomic_load_n(&me->woken, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&o->cancel_request, __ATOMIC_ACQUIRE))
            appthreads_wait_begin(c, start, timeout);
        unlock_waiters(irq);
        appthreads_relax();
    }
    irq = lock_waiters();
    me->word = NULL; me->woken = 0; me->gpu = 0;
    unlock_waiters(irq);
    return r;
}
// Wakes waiters of the caller's own program only (its memory, its words).
static int wake_word(volatile uint32_t *word, uint32_t max_waiters) {
    unsigned c = appthreads_context();
    struct owner *o;
    if (!c) { int e; o = bind_owner(&e); if (!o) return e; }
    else if (!(o = caller_owner())) return PIN_E_ACCES;
    if (!word || ((uintptr_t)word & 3) || !appthreads_range((const void *)word, 4, 0)) return PIN_E_INVAL;
    unsigned n = 0;
    uint64_t irq = lock_waiters();
    for (unsigned i=0; i<=PIN_THREAD_MAX_WORKERS && n<max_waiters; i++) {
        struct waiter *w = waiter(o, i);
        if (i && workers[i-1].o != o) continue;
        if (w->word == word && !__atomic_load_n(&w->woken, __ATOMIC_RELAXED)) {
            __atomic_store_n(&w->woken, 1, __ATOMIC_RELEASE); n++;
            appthreads_wake(i);
        }
    }
    unlock_waiters(irq);
    return (int)n;
}
void appthreads_worker(unsigned index) {
    struct worker *w = &workers[index-1];
    checkpoint();
    worker_exit(w->desc.entry(w->desc.arg));
}
void appthreads_retired(unsigned index) {
    __atomic_store_n(&workers[index-1].state, DONE, __ATOMIC_RELEASE);
}
// Something of p's is live in its worker set: a worker (running or not yet
// joined), a main call, a loading job, main TLS or a core request of its
// own. A set with none of these is just left over and costs nothing.
static int owner_busy(const struct owner *o) {
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++)
        if (workers[i].o == o && __atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) != FREE) return 1;
    return o->dispatching || o->main_tls || loading_owner == o ||
           o->worker_cores != appthreads_default_cores(o->p);
}
int appthreads_owned(const struct prog *p) { struct owner *o = owner_of(p); return o && owner_busy(o); }
// May p be suspended? Either nothing of its worker set is live, or it asked
// to be quiesced (it will join its workers on SUSPENDING).
int appthreads_suspendable(const struct prog *p) {
    struct owner *o = owner_of(p);
    return !o || !owner_busy(o) || o->quiesce;
}
// Nothing left that runs or holds app memory on another context: no worker
// (running or unjoined), no main call, no loading job. Main TLS and the core
// request do not count; the set goes at the freeze (appthreads_stop).
int appthreads_quiesced(const struct prog *p) {
    struct owner *o = owner_of(p);
    if (!o) return 1;
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++)
        if (workers[i].o == o && __atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) != FREE) return 0;
    return !o->dispatching && loading_owner != o;
}
int appthreads_live_workers(const struct prog *p) {
    struct owner *o = owner_of(p);
    int n = 0;
    for (unsigned i=0; o && i<PIN_THREAD_MAX_WORKERS; i++)
        if (workers[i].o == o && __atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) == RUNNING) n++;
    return n;
}
static void notify(struct owner *o) {
    uint64_t irq = lock_waiters();
    for (unsigned i=1; i<=PIN_THREAD_MAX_WORKERS; i++) if (workers[i-1].o == o) appthreads_wake(i);
    unlock_waiters(irq);
}
// Pauses only p's workers; the 2 s acknowledgment is p's alone.
void appthreads_pause(struct prog *p) {
    struct owner *o = owner_of(p);
    if (!o) return;
    if (o->pause_generation == UINT32_MAX) appthreads_fatal();
    uint32_t epoch = ++o->pause_generation;
    __atomic_store_n(&o->pause_request, epoch, __ATOMIC_RELEASE);
    notify(o);
    uint64_t start = appthreads_clock();
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++)
        while (workers[i].o == o && __atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) == RUNNING &&
               __atomic_load_n(&workers[i].parked, __ATOMIC_ACQUIRE) != epoch) {
            if (appthreads_clock()-start > 2000000) appthreads_fatal();
            appthreads_relax();
        }
}
int appthreads_paused(const struct prog *p) {
    struct owner *o = owner_of(p);
    return o && __atomic_load_n(&o->pause_request, __ATOMIC_ACQUIRE) != 0;
}
void appthreads_resume(struct prog *p) {
    struct owner *o = owner_of(p);
    if (o) {
        __atomic_store_n(&o->pause_request, 0, __ATOMIC_RELEASE);
        notify(o);
    }
}
// p's workers are cancelled and retired, then its set is gone. Other
// programs' workers carry on.
void fgrelay_owner_gone(struct prog *p) __attribute__((weak));   // fgrelay.c: its posted calls end first
void appthreads_stop(struct prog *p) {
    if (fgrelay_owner_gone) fgrelay_owner_gone(p);
    struct owner *o = owner_of(p);
    if (!o) return;
    __atomic_store_n(&o->cancel_request, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&o->pause_request, 0, __ATOMIC_RELEASE);
    notify(o);
    uint64_t start = appthreads_clock();
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++) {
        if (workers[i].o != o) continue;
        while (__atomic_load_n(&workers[i].state, __ATOMIC_ACQUIRE) == RUNNING) {
            if (appthreads_clock()-start > 2000000) appthreads_fatal();
            appthreads_relax();
        }
        workers[i].o = NULL;
        __atomic_store_n(&workers[i].state, FREE, __ATOMIC_RELEASE);
    }
    uint64_t irq=lock_waiters();
    if (loading_owner == o) { memset(&loading,0,sizeof(loading));loading_handle=loading_worker=0;loading_owner=NULL; }
    memset(o, 0, sizeof(*o));                    // o->p = NULL: the entry is free
    unlock_waiters(irq);
}
static int64_t gpu_submit_cl(const struct pin_v3d_submit_cl *s) {
    int r=checkpoint();if(r)return r;
    if(!s || !appthreads_range(s,sizeof(*s),0))return PIN_E_INVAL;
    return abi_gpu_submit_worker(caller_owner()->p,s);
}
static int gpu_poll(int64_t fence) {
    int r=checkpoint();if(r)return r;
    return abi_gpu_poll_worker(caller_owner()->p,fence);
}
static int64_t gpu_submit_csd(const struct pin_v3d_submit_csd *s) {
    int r=checkpoint();if(r)return r;
    if(!s || !appthreads_range(s,sizeof(*s),0))return PIN_E_INVAL;
    return abi_gpu_submit_csd_worker(caller_owner()->p,s);
}
void appthreads_gpu_notify(void) {
    uint64_t irq=lock_waiters();
    __atomic_add_fetch(&gpu_epoch,1,__ATOMIC_RELEASE);
    for(unsigned c=1;c<=PIN_THREAD_MAX_WORKERS;c++)
        if(waiters[c].gpu)appthreads_wake(c);
    unlock_waiters(irq);
}
static int gpu_wait(int64_t fence,uint64_t timeout) {
    unsigned c=appthreads_context();
    if(!c || c>PIN_THREAD_MAX_WORKERS)return PIN_E_ACCES;
    uint64_t start=appthreads_clock();
    int r;
    for(;;) {
        r=checkpoint();if(r)break;
        struct owner *o=caller_owner();
        uint64_t epoch=__atomic_load_n(&gpu_epoch,__ATOMIC_ACQUIRE);
        r=abi_gpu_poll_worker(o->p,fence); // never take L_GRES while holding wait_lock
        if(r!=PIN_E_TIMEDOUT)break;
        if(timeout!=UINT64_MAX && appthreads_clock()-start>=timeout)break;
        uint64_t irq=lock_waiters();
        // Completion either changes the epoch before arming, or wakes the
        // armed sleeper under this same lock. No lost-completion window.
        if(epoch==__atomic_load_n(&gpu_epoch,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&o->pause_request,__ATOMIC_ACQUIRE) &&
           !__atomic_load_n(&o->cancel_request,__ATOMIC_ACQUIRE)) {
            waiters[c].gpu=1;
            appthreads_wait_begin(c,start,timeout);
        }
        unlock_waiters(irq);
        appthreads_relax();
    }
    clear_waiter(c);
    return r;
}
static const struct pin_threads_api api = {
    PIN_THREADS_ABI, 6, sizeof(api), 0, query, create, join, current,
    tls_set, tls_get, checkpoint, wait_word, wake_word, worker_exit, appthreads_clock, context_index, main_call,
    gpu_submit_cl,gpu_poll,gpu_wait,gpu_submit_csd
};
const struct pin_threads_api *appthreads_table(uint32_t size) {
    return appthreads_available() && size <= sizeof(api) ? &api : NULL;
}
static int loading_begin(const struct pin_loading_desc *d,uint64_t *handle) {
    if(appthreads_context())return PIN_E_ACCES;
    if(!d || !handle || !appthreads_range(d,sizeof(*d),0) || !appthreads_range(handle,sizeof(*handle),0))return PIN_E_INVAL;
    struct pin_loading_desc copy=*d;
    if(copy.size!=sizeof(copy) || copy.flags&~PIN_LOADING_CANCELABLE || !memchr(copy.title,0,48) || !memchr(copy.stage,0,48))return PIN_E_INVAL;
    BIND(o);
    uint64_t irq=lock_waiters();
    if(loading.state==PIN_LOADING_RUNNING || loading_generation==UINT64_MAX){unlock_waiters(irq);return PIN_E_BUSY;}
    loading_owner=o;
    loading=(struct pin_loading_status){.size=sizeof(loading),.state=PIN_LOADING_RUNNING,.flags=copy.flags,.progress=-1,.revision=1};
    memcpy(loading.title,copy.title,48);memcpy(loading.stage,copy.stage,48);
    loading_handle=++loading_generation;loading_worker=0;loading_pulse=loading_started=appthreads_clock();*handle=loading_handle;
    unlock_waiters(irq);return 0;
}
static int loading_attach(uint64_t handle,uint64_t worker) {
    struct owner *o=caller_owner();
    if(appthreads_context() || !o)return PIN_E_ACCES;
    uint64_t irq=lock_waiters();int r=PIN_E_NOENT;
    if(handle==loading_handle && loading.state==PIN_LOADING_RUNNING && !loading_worker && loading_owner==o)
        for(unsigned i=0;i<PIN_THREAD_MAX_WORKERS;i++)if(workers[i].handle==worker && workers[i].o==o && __atomic_load_n(&workers[i].state,__ATOMIC_ACQUIRE)!=FREE){loading_worker=worker;loading_pulse=appthreads_clock();r=0;break;}
    unlock_waiters(irq);return r;
}
static int loading_update(uint64_t handle,const struct pin_loading_update *u) {
    int r=checkpoint();if(r)return r;
    if(!u || !appthreads_range(u,sizeof(*u),0))return PIN_E_INVAL;
    struct pin_loading_update copy=*u;
    if(copy.size!=sizeof(copy) || copy.progress< -1 || copy.progress>1000 || !memchr(copy.stage,0,48))return PIN_E_INVAL;
    uint64_t irq=lock_waiters();r=PIN_E_NOENT;
    if(handle==loading_handle && loading_owner && loading_owner==caller_owner() && loading.state==PIN_LOADING_RUNNING){loading.progress=copy.progress;memcpy(loading.stage,copy.stage,48);loading.revision++;r=0;}
    unlock_waiters(irq);return r;
}
static int loading_status(uint64_t handle,struct pin_loading_status *out) {
    if(caller())return PIN_E_ACCES;
    if(!out || !appthreads_range(out,sizeof(*out),0) || out->size!=sizeof(*out))return PIN_E_INVAL;
    uint64_t irq=lock_waiters();int r=PIN_E_NOENT;
    if(handle==loading_handle && loading_owner && loading_owner==caller_owner() && loading.state){*out=loading;r=0;}
    unlock_waiters(irq);return r;
}
static int loading_cancel(uint64_t handle) {
    if(caller())return PIN_E_ACCES;
    uint64_t irq=lock_waiters();int r=PIN_E_NOENT;
    if(handle==loading_handle && loading_owner && loading_owner==caller_owner() && loading.state==PIN_LOADING_RUNNING){
        r=PIN_E_ACCES;if(loading.flags&PIN_LOADING_CANCELABLE){loading.cancel_requested=1;loading.revision++;r=0;}
    }
    unlock_waiters(irq);return r;
}
static int loading_finish(uint64_t handle,int result) {
    if(appthreads_context() || caller())return PIN_E_ACCES;
    uint64_t irq=lock_waiters();int r=PIN_E_NOENT;
    if(handle==loading_handle && loading_owner && loading_owner==caller_owner() && loading.state==PIN_LOADING_RUNNING){
        r=0;
        for(unsigned i=0;i<PIN_THREAD_MAX_WORKERS;i++)if(loading_worker && workers[i].handle==loading_worker && __atomic_load_n(&workers[i].state,__ATOMIC_ACQUIRE)==RUNNING)r=PIN_E_BUSY;
        if(!r){loading.result=result;loading.state=result==PIN_LOADING_CANCELLED?PIN_LOADING_CANCELED:result?PIN_LOADING_FAILED:PIN_LOADING_DONE;loading.revision++;}
    }
    unlock_waiters(irq);return r;
}
static const struct pin_loading_api loading_api={PIN_LOADING_ABI,0,sizeof(loading_api),0,
    loading_begin,loading_attach,loading_update,loading_status,loading_cancel,loading_finish};
const struct pin_loading_api *appthreads_loading_table(uint32_t size) {
    return appthreads_available() && size<=sizeof(loading_api)?&loading_api:NULL;
}
int appthreads_loading_snapshot(const struct prog *p,struct pin_loading_status *out) {
    uint64_t irq=lock_waiters();int active=p && loading_owner && loading_owner->p==p && loading.state==PIN_LOADING_RUNNING;
    if(active && appthreads_clock()-loading_started<150000){unlock_waiters(irq);return 0;}
    if(active) {
        *out=loading;
        if(loading_worker && appthreads_clock()-loading_pulse>5000000){
            out->progress=-2;memset(out->stage,0,sizeof(out->stage));
            memcpy(out->stage,"Worker not responding",22);
        }
    }
    unlock_waiters(irq);return active;
}
int appthreads_loading_input(const struct prog *p,uint32_t type,uint32_t code,int value) {
    if(!((type==PIN_EV_KEY_DOWN && code==41) || (type==PIN_EV_PAD_BUTTON && code==PIN_PAD_B && value)))return 0;
    uint64_t irq=lock_waiters();int take=p && loading_owner && loading_owner->p==p && loading.state==PIN_LOADING_RUNNING && (loading.flags&PIN_LOADING_CANCELABLE);
    if(take){loading.cancel_requested=1;loading.revision++;}
    unlock_waiters(irq);return take;
}
