// Host test of the worker request queue (src/kernel/wreq.c) with real host
// threads: a "core 0" thread runs wreq_chore, "workers" submit and wait.
// The ops are faked here (wreq_sys.c is the console's). GPL-2.0-or-later.
#define _POSIX_C_SOURCE 200809L
#include "wreq.h"
#include "appthreads.h"
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- the appthreads platform, faked ----
static _Thread_local unsigned ctx;
static _Thread_local struct prog *me;
static int game_obj, dash_obj;
#define GAME ((struct prog *)&game_obj)
#define DASH ((struct prog *)&dash_obj)
static volatile uint32_t checkpoints, wakes, kicks;
int appthreads_available(void) { return 1; }
unsigned appthreads_context(void) { return ctx; }
struct prog *appthreads_caller(void) { return me; }
int appthreads_range(const void *p, uint64_t n, int k) { (void)k; return p && n && n <= UINTPTR_MAX - (uintptr_t)p; }
uint64_t appthreads_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000; }
uint64_t appthreads_irq_save(void) { return 0; }
void appthreads_irq_restore(uint64_t f) { (void)f; }
int appthreads_checkpoint(void) { __atomic_add_fetch(&checkpoints, 1, __ATOMIC_RELAXED); sched_yield(); return 0; }
void appthreads_poll(void) {}
void appthreads_relax(void) { sched_yield(); }
void appthreads_wait_begin(unsigned i, uint64_t s, uint64_t t) { (void)i; (void)s; assert(t <= WREQ_WAIT_SLICE); }
void appthreads_wake(unsigned i) { (void)i; __atomic_add_fetch(&wakes, 1, __ATOMIC_RELAXED); }

// ---- the ops, faked ----
static volatile uint32_t exec_gate = 1, in_exec, drops, gone_calls, exec_calls, slow_us;
static volatile int recv_ready;
static struct prog *gone_owner;
int wreq_exec(struct wreq_slot *s, uint64_t now)
{
    (void)now;
    __atomic_add_fetch(&exec_calls, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&in_exec, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&exec_gate, __ATOMIC_ACQUIRE)) sched_yield();
    if (slow_us) { uint64_t t = appthreads_clock(); while (appthreads_clock() - t < slow_us) ; }
    __atomic_store_n(&in_exec, 0, __ATOMIC_RELEASE);
    switch (s->r.op) {
    case PIN_REQ_FILE_READ: {                     // 1 KB per pass: AGAIN until done
        uint64_t k = s->r.len - (uint64_t)s->aux;
        if (k > 1024) k = 1024;
        for (uint64_t i = 0; i < k; i++) s->buf[s->aux + i] = (uint8_t)(s->aux + i);
        s->aux += (int64_t)k;
        if ((uint64_t)s->aux < s->r.len) return WREQ_X_AGAIN;
        s->result = s->aux; s->out_len = (uint32_t)s->aux;
        return WREQ_X_DONE;
    }
    case PIN_REQ_FILE_STAT:
        s->out.st.size = strlen(s->str); s->out_len = sizeof s->out.st; s->result = 0;
        return WREQ_X_DONE;
    case PIN_REQ_NET_RESOLVE: s->aux = 1; s->result = 0; return WREQ_X_BLOCKED;   // never answers
    case PIN_REQ_NET_RECV:
        if (!__atomic_load_n(&recv_ready, __ATOMIC_ACQUIRE)) { s->result = 0; return WREQ_X_BLOCKED; }
        memset(s->buf, 7, 3); s->result = 3; s->out_len = 3;
        return WREQ_X_DONE;
    case PIN_REQ_FILE_WRITE: s->result = (int64_t)s->r.len; return WREQ_X_DONE;
    case PIN_REQ_SUSPEND_LIST: {                  // 3 suspended games; entries from a on
        struct pin_suspend_entry *e = (struct pin_suspend_entry *)s->buf;
        uint32_t n = 0;
        for (int64_t i = s->r.a; i < 3 && n < s->r.len / sizeof *e; i++, n++) {
            memset(&e[n], 0, sizeof e[n]); snprintf(e[n].id, sizeof e[n].id, "game%d", (int)i); e[n].valid = 1;
        }
        s->result = 3; s->out_len = n * (uint32_t)sizeof *e;
        return WREQ_X_DONE;
    }
    default: s->result = 0; return WREQ_X_DONE;
    }
}
int wreq_drop(struct wreq_slot *s) { if (s->aux) __atomic_add_fetch(&drops, 1, __ATOMIC_RELAXED); s->aux = 0; return WREQ_X_DONE; }
void wreq_sys_owner_gone(struct prog *p) { assert(!__atomic_load_n(&in_exec, __ATOMIC_ACQUIRE)); gone_owner = p; gone_calls++; }
void wreq_kick(void) { __atomic_add_fetch(&kicks, 1, __ATOMIC_RELAXED); }

// ---- core 0 ----
static volatile int core0_run = 1;
static volatile uint32_t passes;
static void *core0(void *a)
{
    (void)a;
    while (__atomic_load_n(&core0_run, __ATOMIC_ACQUIRE)) { wreq_chore(); passes++; sched_yield(); }
    return 0;
}

static void *gone(void *p) { wreq_owner_gone(p); return 0; }
static const struct pin_req_api *rq;
static struct pin_req mk(uint32_t op) { struct pin_req r; memset(&r, 0, sizeof r); r.size = sizeof r; r.op = op; return r; }
static int64_t call(struct pin_req r, void *out, uint64_t cap)
{
    int64_t t = rq->submit(&r);
    assert(t > 0);
    assert(rq->wait(t, UINT64_MAX) == 0);
    return rq->finish(t, out, cap);
}

// Several workers of two programs, each reading and checking 40 KB.
static void *reader(void *a)
{
    ctx = (unsigned)(uintptr_t)a; me = ctx & 1 ? GAME : DASH;
    static _Thread_local uint8_t buf[40000];
    for (int round = 0; round < 20; round++) {
        struct pin_req r = mk(PIN_REQ_FILE_READ); r.a = 1; r.len = sizeof buf;
        memset(buf, 0xEE, sizeof buf);
        assert(call(r, buf, sizeof buf) == (int64_t)sizeof buf);
        for (unsigned i = 0; i < sizeof buf; i++) assert(buf[i] == (uint8_t)i);
    }
    return 0;
}

int main(void)
{
    rq = wreq_table(sizeof *rq);
    assert(rq && rq->abi_major == PIN_REQ_ABI && rq->size == sizeof *rq);
    pthread_t c0; pthread_create(&c0, 0, core0, 0);
    ctx = 1; me = GAME;

    // caps, bad requests
    struct pin_req_caps caps = { sizeof caps, 0, 0, 0 };
    assert(rq->query(&caps) == 0 && caps.max_pending == WREQ_PER_OWNER && caps.max_data == PIN_REQ_MAX_DATA);
    struct pin_req bad = mk(99);
    assert(rq->submit(&bad) == PIN_E_INVAL);
    bad = mk(PIN_REQ_FILE_READ); bad.len = PIN_REQ_MAX_DATA + 1;
    assert(rq->submit(&bad) == PIN_E_INVAL);
    bad = mk(PIN_REQ_FILE_STAT); bad.str = 0;
    assert(rq->submit(&bad) == PIN_E_INVAL);
    char longp[400]; memset(longp, 'a', sizeof longp - 1); longp[399] = 0;
    bad.str = longp;
    assert(rq->submit(&bad) == PIN_E_NAMETOOLONG);
    assert(rq->submit(0) == PIN_E_INVAL);

    // a round trip with a struct output; the string is copied at submit
    char path[32] = "saves/slot1.dat";
    struct pin_req st = mk(PIN_REQ_FILE_STAT); st.str = path;
    int64_t t = rq->submit(&st);
    memset(path, 0, sizeof path);                 // the program may reuse it at once
    assert(rq->wait(t, UINT64_MAX) == 0);
    struct pin_stat so;
    assert(rq->finish(t, &so, 8) == PIN_E_INVAL); // too small: the ticket stays
    assert(rq->finish(t, &so, sizeof so) == 0 && so.size == 15);
    assert(rq->finish(t, &so, sizeof so) == PIN_E_NOENT);   // collected once

    // another context or program can't touch the ticket
    st.str = "x";
    t = rq->submit(&st);
    ctx = 2; assert(rq->wait(t, 0) == PIN_E_NOENT && rq->cancel(t) == PIN_E_NOENT); ctx = 1;
    me = DASH; assert(rq->finish(t, &so, sizeof so) == PIN_E_NOENT); me = GAME;
    assert(rq->wait(t, UINT64_MAX) == 0 && rq->finish(t, &so, sizeof so) == 0);

    // the data path: chunked reads, two programs, eight workers at once
    pthread_t w[8];
    for (unsigned i = 0; i < 8; i++) pthread_create(&w[i], 0, reader, (void *)(uintptr_t)(i + 1));
    for (unsigned i = 0; i < 8; i++) pthread_join(w[i], 0);
    assert(wreq_active() == 0);
    printf("wreq: 160 reads of 40 KB by 8 workers of 2 programs ok (%u passes)\n", passes);

    // the suspended games (PIN_REQ_SUSPEND_LIST): whole entries only, at most WREQ_SUSP_MAX
    struct pin_suspend_entry se[4];
    struct pin_req sl = mk(PIN_REQ_SUSPEND_LIST); sl.len = sizeof se;
    memset(se, 0, sizeof se);
    assert(call(sl, se, sizeof se) == 3 && !strcmp(se[0].id, "game0") && !strcmp(se[2].id, "game2") && !se[3].id[0]);
    sl.a = 2; sl.len = sizeof se[0];
    assert(call(sl, se, sizeof se[0]) == 3 && !strcmp(se[0].id, "game2"));
    bad = mk(PIN_REQ_SUSPEND_LIST); bad.len = sizeof se[0] + 1; assert(rq->submit(&bad) == PIN_E_INVAL);
    bad.len = (WREQ_SUSP_MAX + 1) * sizeof se[0]; assert(rq->submit(&bad) == PIN_E_INVAL);
    bad.len = sizeof se[0]; bad.a = -1; assert(rq->submit(&bad) == PIN_E_INVAL);
    printf("wreq: suspend list round trip and bounds ok\n");

    // writes copy the data at submit
    uint8_t src[100]; memset(src, 1, sizeof src);
    struct pin_req wr = mk(PIN_REQ_FILE_WRITE); wr.a = 1; wr.data = src; wr.len = sizeof src;
    assert(call(wr, 0, 0) == 100);
    wr.data = 0; assert(rq->submit(&wr) == PIN_E_INVAL);

    // would-block: kept until progress or the deadline, then the would-block answer
    uint8_t rb[8];
    struct pin_req rv = mk(PIN_REQ_NET_RECV); rv.a = 3; rv.len = sizeof rb; rv.timeout_us = 20000;
    uint64_t t0 = appthreads_clock();
    assert(call(rv, rb, sizeof rb) == 0);
    assert(appthreads_clock() - t0 >= 20000);
    rv.timeout_us = 5000000;
    t = rq->submit(&rv);
    assert(rq->wait(t, 30000) == PIN_E_TIMEDOUT);  // the worker's own timeout: the ticket stays
    __atomic_store_n(&recv_ready, 1, __ATOMIC_RELEASE);
    t0 = appthreads_clock();
    assert(rq->wait(t, UINT64_MAX) == 0 && appthreads_clock() - t0 < 1000000);
    assert(rq->finish(t, rb, sizeof rb) == 3 && rb[0] == 7);
    printf("wreq: would-block ops wait for the deadline or for progress ok\n");

    // the per-program cap and the console's queue
    int64_t held[WREQ_PER_OWNER];
    uint32_t x0 = exec_calls;
    struct pin_req rs = mk(PIN_REQ_NET_RESOLVE); rs.str = "example.org"; rs.timeout_us = 60000000;
    for (unsigned i = 0; i < WREQ_PER_OWNER; i++) assert((held[i] = rq->submit(&rs)) > 0);
    assert(rq->submit(&rs) == PIN_E_AGAIN);
    while (exec_calls - x0 < WREQ_PER_OWNER) sched_yield();   // every lookup started
    me = DASH; t = rq->submit(&st); assert(t > 0); me = GAME;   // another program still can
    // cancelling a pending lookup: core 0 drops it, then the slot is free again
    uint32_t d0 = drops;
    for (unsigned i = 0; i < WREQ_PER_OWNER; i++) assert(rq->cancel(held[i]) == 0);
    me = DASH; assert(rq->wait(t, UINT64_MAX) == 0 && rq->finish(t, &so, sizeof so) == 0); me = GAME;
    for (int i = 0; i < 5000 && wreq_active(); i++) { struct timespec z = {0, 1000000}; nanosleep(&z, 0); }
    if (wreq_active() || drops - d0 != WREQ_PER_OWNER) fprintf(stderr, "active %u drops %u\n", wreq_active(), drops - d0);
    assert(wreq_active() == 0 && drops - d0 == WREQ_PER_OWNER);
    for (unsigned i = 0; i < WREQ_PER_OWNER; i++) assert((held[i] = rq->submit(&st)) > 0);
    for (unsigned i = 0; i < WREQ_PER_OWNER; i++) { assert(rq->wait(held[i], UINT64_MAX) == 0); assert(rq->finish(held[i], &so, sizeof so) == 0); }
    printf("wreq: per-program cap, cancel and lookup drop ok\n");

    // a worker ends: its finished answers are freed, its pending ones dropped
    ctx = 5;
    x0 = exec_calls;
    int64_t a = rq->submit(&st), b = rq->submit(&rs);
    assert(rq->wait(a, UINT64_MAX) == 0);
    while (exec_calls - x0 < 2) sched_yield();
    d0 = drops;
    wreq_context_gone(5);
    for (int i = 0; i < 1000 && wreq_active(); i++) { struct timespec z = {0, 1000000}; nanosleep(&z, 0); }
    assert(wreq_active() == 0 && drops - d0 == 1);
    assert(rq->finish(a, &so, sizeof so) == PIN_E_NOENT && rq->wait(b, 0) == PIN_E_NOENT);
    ctx = 1;

    // teardown while core 0 is inside one of the owner's ops: it waits for
    // that op, frees the rest without core 0, then closes the owner's files
    __atomic_store_n(&exec_gate, 0, __ATOMIC_RELEASE);
    int64_t busy = rq->submit(&st);
    while (!__atomic_load_n(&in_exec, __ATOMIC_ACQUIRE)) sched_yield();
    int64_t queued = rq->submit(&rs), done_unread;
    (void)queued;
    struct pin_req st2 = st;
    me = DASH; done_unread = rq->submit(&st2); me = GAME;
    pthread_t rel;
    gone_calls = 0;
    pthread_create(&rel, 0, gone, GAME);
    struct timespec z = {0, 20000000}; nanosleep(&z, 0);
    assert(gone_calls == 0);                      // still waiting for core 0's op
    __atomic_store_n(&exec_gate, 1, __ATOMIC_RELEASE);
    pthread_join(rel, 0);
    assert(gone_calls == 1 && gone_owner == GAME);
    assert(rq->wait(busy, 0) == PIN_E_NOENT);
    me = DASH; assert(rq->wait(done_unread, UINT64_MAX) == 0 && rq->finish(done_unread, &so, sizeof so) == 0); me = GAME;
    for (int i = 0; i < 1000 && wreq_active(); i++) nanosleep(&z, 0);
    assert(wreq_active() == 0);
    printf("wreq: worker exit and owner teardown ok\n");

    // fairness: slow ops, one pass stops at the budget (one op at least)
    __atomic_store_n(&core0_run, 0, __ATOMIC_RELEASE);
    pthread_join(c0, 0);
    slow_us = 150;
    for (unsigned i = 0; i < 10; i++) held[i] = rq->submit(&st);
    uint32_t e0 = exec_calls;
    uint64_t p0 = appthreads_clock();
    wreq_chore();
    uint64_t took = appthreads_clock() - p0;
    unsigned ran = exec_calls - e0;
    assert(ran >= 1 && ran <= (WREQ_BUDGET_US + 149) / 150 + 1 && took < WREQ_BUDGET_US + 400);
    while (wreq_active()) wreq_chore();
    for (unsigned i = 0; i < 10; i++) assert(rq->finish(held[i], &so, sizeof so) == 0);
    slow_us = 0;
    // idle: a pass with nothing queued touches no op
    e0 = exec_calls;
    for (int i = 0; i < 100000; i++) wreq_chore();
    assert(exec_calls == e0);
    printf("wreq: budget (%u ops in %llu us) and idle pass ok\n", ran, (unsigned long long)took);
    printf("wreq host test: all ok\n");
    return 0;
}
