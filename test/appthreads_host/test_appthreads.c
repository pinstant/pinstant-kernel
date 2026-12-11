// Production worker lifecycle/wait state machine with real host threads.
// GPL-2.0-or-later
#define _POSIX_C_SOURCE 200809L
#include "appthreads.h"
#include "pin_abi.h"
#include <assert.h>
#include <pthread.h>
#include <setjmp.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>

static _Thread_local unsigned context, irq_mask;
static _Thread_local jmp_buf leave_worker;
static pthread_t threads[PIN_THREAD_MAX_WORKERS];
static unsigned launched[PIN_THREAD_MAX_WORKERS];
static int dummy_owner, available = 1;
static volatile uint32_t gate, ready, count;
static const struct pin_threads_api *api;
static const struct pin_loading_api *jobs;
static int job_worker(void *arg) {
    uint64_t handle=*(uint64_t *)arg;
    struct pin_loading_update update={.size=sizeof(update),.progress=375,.stage="Compiling test"};
    assert(jobs->update(handle,&update)==0);
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
    for(;;){
        struct pin_loading_status s={.size=sizeof(s)};assert(!jobs->status(handle,&s));
        if(s.cancel_requested)return 42;
        api->yield();
    }
}
static unsigned tls_markers[PIN_THREAD_MAX_WORKERS+1];
static volatile uint32_t gpu_calls,gpu_complete;
static volatile uint32_t gpu_test_mode,gpu_race,gpu_parks;
static uint32_t parked[PIN_THREAD_MAX_WORKERS+1];
static uint64_t parked_start[PIN_THREAD_MAX_WORKERS+1],parked_timeout[PIN_THREAD_MAX_WORKERS+1];
int64_t abi_gpu_submit_worker(struct prog *p,const struct pin_v3d_submit_cl *s) {
    assert(p==(struct prog *)&dummy_owner && context && s);
    __atomic_add_fetch(&gpu_calls,1,__ATOMIC_RELAXED);return 101;
}
int64_t abi_gpu_submit_csd_worker(struct prog *p,const struct pin_v3d_submit_csd *s) {
    assert(p==(struct prog *)&dummy_owner && context && s);
    __atomic_add_fetch(&gpu_calls,1,__ATOMIC_RELAXED);return 102;
}
int abi_gpu_poll_worker(struct prog *p,int64_t fence) {
    assert(p==(struct prog *)&dummy_owner && context && fence==101);
    if(__atomic_exchange_n(&gpu_race,0,__ATOMIC_ACQ_REL)) {
        __atomic_store_n(&gpu_complete,1,__ATOMIC_RELEASE);
        appthreads_gpu_notify(); // completion between poll snapshot and sleep registration
        return PIN_E_TIMEDOUT;
    }
    return __atomic_load_n(&gpu_complete,__ATOMIC_ACQUIRE)?0:PIN_E_TIMEDOUT;
}
static int direct_gpu_worker(void *unused) {
    (void)unused;
    struct pin_v3d_submit_cl s={0};
    assert(api->gpu_submit_cl(NULL)==PIN_E_INVAL);
    assert(api->gpu_submit_cl(&s)==101);
    struct pin_v3d_submit_csd csd={0};
    assert(api->gpu_submit_csd(NULL)==PIN_E_INVAL);
    assert(api->gpu_submit_csd(&csd)==102);
    assert(api->gpu_poll(101)==PIN_E_TIMEDOUT);
    __atomic_store_n(&gpu_complete,1,__ATOMIC_RELEASE);
    assert(api->gpu_poll(101)==0);return 42;
}
static int gpu_sleep_worker(void *arg) {
    unsigned mode=(unsigned)(uintptr_t)arg;
    assert(api->gpu_wait(101,0)==PIN_E_TIMEDOUT);
    if(mode==0) {assert(api->gpu_wait(101,1000)==PIN_E_TIMEDOUT);return 42;}
    if(mode==2)__atomic_store_n(&gpu_race,1,__ATOMIC_RELEASE);
    assert(!api->gpu_wait(101,UINT64_MAX));return 42;
}
int appthreads_available(void) { return available; }
unsigned appthreads_context(void) { return context; }
struct prog *appthreads_foreground(void) { return context ? NULL : (struct prog *)&dummy_owner; }
int appthreads_range(const void *p, uint64_t n, int executable) {
    (void)executable;
    return p && n && n <= UINTPTR_MAX-(uintptr_t)p;
}
static void *run(void *arg) {
    context = (unsigned)(uintptr_t)arg;
    if (!setjmp(leave_worker)) appthreads_worker(context);
    appthreads_retired(context);
    return NULL;
}
int appthreads_launch(unsigned index, void *stack, uint64_t size) {
    assert(irq_mask);
    (void)stack; (void)size; // host uses pthread's stack; ARM platform owns stack switch
    if (launched[index-1]) pthread_join(threads[index-1], NULL);
    launched[index-1] = 1;
    return pthread_create(&threads[index-1], NULL, run, (void *)(uintptr_t)index) ? PIN_E_BUSY : 0;
}
void appthreads_finish(void) { longjmp(leave_worker, 1); }
uint64_t appthreads_clock(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec*1000000 + t.tv_nsec/1000;
}
uint64_t appthreads_irq_save(void) { unsigned old = irq_mask; irq_mask = 1; return old; }
void appthreads_irq_restore(uint64_t flags) { irq_mask = (unsigned)flags; }
void appthreads_wait_begin(unsigned index, uint64_t start, uint64_t timeout) {
    if(!gpu_test_mode)return;
    parked_start[index]=start;parked_timeout[index]=timeout;
    __atomic_store_n(&parked[index],1,__ATOMIC_RELEASE);
    __atomic_add_fetch(&gpu_parks,1,__ATOMIC_RELEASE);
}
void appthreads_wake(unsigned index) { __atomic_store_n(&parked[index],0,__ATOMIC_RELEASE); }
void appthreads_relax(void) {
    while(context && gpu_test_mode && __atomic_load_n(&parked[context],__ATOMIC_ACQUIRE)) {
        if(parked_timeout[context]!=UINT64_MAX && appthreads_clock()-parked_start[context]>=parked_timeout[context])
            __atomic_store_n(&parked[context],0,__ATOMIC_RELEASE);
        sched_yield();
    }
    sched_yield();
}
void appthreads_poll(void) { appthreads_dispatch(); sched_yield(); }
void appthreads_fatal(void) { assert(!"Lifecycle checkpoint timed out"); abort(); }
static void wait_ready(unsigned n) {
    uint64_t start = appthreads_clock();
    while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) < n) {
        assert(appthreads_clock()-start < 2000000); sched_yield();
    }
}
static int blocked(void *arg) {
    unsigned i = (unsigned)(uintptr_t)arg;
    assert(api->current() != 0);
    assert(api->context_index() == context);
    assert(api->tls_get() == &tls_markers[i]);
    __atomic_add_fetch(&ready, 1, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&gate, __ATOMIC_ACQUIRE)) {
        int r = api->wait_word(&gate, 0, 1000);
        assert(r == 0 || r == PIN_E_AGAIN || r == PIN_E_TIMEDOUT);
        assert(api->tls_get() == &tls_markers[i]);
    }
    for (unsigned j=0; j<10000; j++) {
        __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
        assert(api->yield() == 0);
    }
    assert(api->tls_set(arg) == 0 && api->tls_get() == arg);
    return (int)i*11;
}
static int explicit_exit(void *arg) { (void)arg; api->exit(77); abort(); }
static volatile uint32_t request, reply;
static int pingpong(void *arg) {
    (void)arg;
    for (unsigned i=1; i<=10000; i++) {
        uint32_t value;
        while ((value=__atomic_load_n(&request, __ATOMIC_ACQUIRE)) < i) {
            int r=api->wait_word(&request, value, 1000000);
            assert(r == 0 || r == PIN_E_AGAIN);
        }
        __atomic_store_n(&reply, i, __ATOMIC_RELEASE);
        assert(api->wake_word(&reply, 1) >= 0);
    }
    return 99;
}
static int hot_loop(void *arg) {
    (void)arg;
    __atomic_store_n(&ready, 1, __ATOMIC_RELEASE);
    for (;;) {
        __atomic_add_fetch(&count, 1, __ATOMIC_RELAXED);
        api->yield();
    }
    return 0;
}
static unsigned callback_depth, callback_count;
static int64_t main_callback(void *arg) {
    assert(!context && api->current() == 0 && api->tls_get() == &tls_markers[0]);
    assert(appthreads_main_call_active(appthreads_foreground()));
    assert(!callback_depth++);
    appthreads_dispatch(); // recursive event pumping cannot dispatch another call
    int64_t nested;
    assert(api->main_call(main_callback,arg,&nested) == PIN_E_BUSY);
    callback_count++;
    callback_depth--;
    return *(uint64_t *)arg ^ UINT64_C(0xfedcba9876543210);
}
static int main_call_worker(void *arg) {
    unsigned id = (unsigned)(uintptr_t)arg;
    assert(context && api->tls_get() == &tls_markers[id]);
    for (unsigned i=0;i<200;i++) {
        uint64_t input = ((uint64_t)id << 32) | i;
        int64_t result;
        assert(api->main_call(main_callback,&input,&result) == 0);
        assert((uint64_t)result == (input ^ UINT64_C(0xfedcba9876543210)));
        assert(api->tls_get() == &tls_markers[id]);
    }
    return 42;
}
static int pending_call_worker(void *arg) {
    (void)arg;
    uint64_t input = 123;
    int64_t result;
    __atomic_store_n(&ready,1,__ATOMIC_RELEASE);
    api->main_call(main_callback,&input,&result);
    return 43;
}
int main(void) {
    assert(!appthreads_table(sizeof(struct pin_threads_api)+1));
    available = 0; assert(!appthreads_table(0)); available = 1;
    api = appthreads_table(sizeof(*api)); assert(api);
    struct pin_thread_caps caps = {.size=sizeof(caps)};
    assert(api->query(&caps) == 0 && caps.max_workers == PIN_THREAD_MAX_WORKERS);
    assert((caps.flags & PIN_THREAD_CONTEXT_INDEX) && api->abi_minor >= 2);
    assert(api->context_index() == 0 && !appthreads_owned((struct prog *)&dummy_owner));
    volatile uint32_t preflight = 0;
    assert(api->wait_word(&preflight, 1, 0) == PIN_E_AGAIN);
    assert(appthreads_owned((struct prog *)&dummy_owner));
    appthreads_stop((struct prog *)&dummy_owner);
    assert(api->tls_set(&tls_markers[0]) == 0);
    void *stacks[2] = {aligned_alloc(16, 65536), aligned_alloc(16, 65536)};
    assert(stacks[0] && stacks[1]);
    uint64_t handles[2], extra;
    struct pin_thread_desc d = {sizeof(d), 0, blocked, (void *)1, stacks[0], 65536, &tls_markers[1]};
    assert(api->create(&d, &handles[0]) == 0);
    // A live stack cannot be assigned to another thread.
    assert(api->create(&d, &extra) == PIN_E_INVAL);
    d.stack = stacks[1]; d.arg = (void *)2; d.tls = &tls_markers[2];
    assert(api->create(&d, &handles[1]) == 0 && handles[0] != handles[1]);
    wait_ready(2);
    assert(api->tls_get() == &tls_markers[0] && api->current() == 0);
    assert(api->join(handles[0], NULL, 0) == PIN_E_TIMEDOUT);
    // Poll, expected-value mismatch and wake without a value change.
    volatile uint32_t word = 1;
    assert(api->wait_word(&word, 0, 0) == PIN_E_AGAIN);
    assert(api->wait_word(&word, 1, 0) == PIN_E_TIMEDOUT);
    assert(api->wake_word(&word, 0) == 0);
    appthreads_pause((struct prog *)&dummy_owner);
    appthreads_resume((struct prog *)&dummy_owner);
    __atomic_store_n(&gate, 1, __ATOMIC_RELEASE);
    assert(api->wake_word(&gate, 2) >= 0);
    for (unsigned i=0; i<2; i++) {
        int result;
        assert(api->join(handles[i], &result, 2000000) == 0 && result == (int)(i+1)*11);
        assert(api->join(handles[i], NULL, 0) == PIN_E_NOENT);
    }
    assert(count == 20000);
    d.entry = explicit_exit; d.stack = stacks[0];
    assert(api->create(&d, &extra) == 0 && extra != handles[0]);
    int result;
    assert(api->join(extra, &result, 2000000) == 0 && result == 77);
    d.entry = pingpong;
    assert(api->create(&d, &extra) == 0);
    for (unsigned i=1; i<=10000; i++) {
        __atomic_store_n(&request, i, __ATOMIC_RELEASE);
        assert(api->wake_word(&request, 1) >= 0);
        uint32_t value;
        while ((value=__atomic_load_n(&reply, __ATOMIC_ACQUIRE)) < i) {
            int r=api->wait_word(&reply, value, 1000000);
            assert(r == 0 || r == PIN_E_AGAIN);
        }
    }
    assert(api->join(extra, &result, 2000000) == 0 && result == 99);
    ready = 0; d.entry = hot_loop;
    assert(api->create(&d, &extra) == 0); wait_ready(1);
    for (unsigned i=0; i<1000; i++) {
        appthreads_pause((struct prog *)&dummy_owner);
        unsigned snapshot=__atomic_load_n(&count, __ATOMIC_RELAXED);
        for (unsigned j=0; j<10; j++) sched_yield();
        assert(__atomic_load_n(&count, __ATOMIC_RELAXED) == snapshot);
        appthreads_resume((struct prog *)&dummy_owner);
    }
    appthreads_stop((struct prog *)&dummy_owner);
    assert(api->tls_set(&tls_markers[0]) == 0);
    // Cancellation releases a worker blocked in an infinite word wait.
    gate = 0; ready = 0; d.entry = blocked; d.arg = (void *)1; d.tls = &tls_markers[1];
    assert(api->create(&d, &extra) == 0); wait_ready(1);
    appthreads_pause((struct prog *)&dummy_owner);
    appthreads_stop((struct prog *)&dummy_owner);
    assert(!appthreads_owned((struct prog *)&dummy_owner));
    assert(api->tls_set(&tls_markers[0]) == 0);
    gate = ready = count = 0;
    void *many_stacks[PIN_THREAD_MAX_WORKERS+1];
    uint64_t many[PIN_THREAD_MAX_WORKERS];
    for (unsigned i=0; i<=PIN_THREAD_MAX_WORKERS; i++) {
        many_stacks[i] = aligned_alloc(16,65536); assert(many_stacks[i]);
        d.stack = many_stacks[i]; d.entry = blocked;
        d.arg = (void *)(uintptr_t)(i+1); d.tls = &tls_markers[i<PIN_THREAD_MAX_WORKERS ? i+1 : 0];
        if (i<PIN_THREAD_MAX_WORKERS) assert(api->create(&d,&many[i]) == 0);
        else assert(api->create(&d,&extra) == PIN_E_BUSY);
    }
    wait_ready(PIN_THREAD_MAX_WORKERS);
    appthreads_pause((struct prog *)&dummy_owner);
    appthreads_resume((struct prog *)&dummy_owner);
    __atomic_store_n(&gate,1,__ATOMIC_RELEASE);
    assert(api->wake_word(&gate,PIN_THREAD_MAX_WORKERS) >= 0);
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++) {
        assert(api->join(many[i],&result,10000000) == 0 && result == (int)(i+1)*11);
        free(many_stacks[i]);
    }
    free(many_stacks[PIN_THREAD_MAX_WORKERS]);
    assert(count == PIN_THREAD_MAX_WORKERS*10000);
    // Concurrent worker requests execute on main, including during joins.
    for (unsigned i=0;i<PIN_THREAD_MAX_WORKERS;i++) {
        many_stacks[i] = aligned_alloc(16,65536); assert(many_stacks[i]);
        d.stack = many_stacks[i]; d.entry = main_call_worker;
        d.arg = (void *)(uintptr_t)(i+1); d.tls = &tls_markers[i+1];
        assert(api->create(&d,&many[i]) == 0);
    }
    for (unsigned i=0;i<PIN_THREAD_MAX_WORKERS;i++) {
        assert(api->join(many[i],&result,10000000) == 0 && result == 42);
        free(many_stacks[i]);
    }
    assert(callback_count == PIN_THREAD_MAX_WORKERS*200);
    // Main deliberately does not pump: worker GPU calls must still progress.
    d.stack=stacks[0];d.entry=direct_gpu_worker;d.arg=NULL;d.tls=&tls_markers[1];
    assert(api->abi_minor>=4 && caps.flags&PIN_THREAD_GPU_ASYNC);
    assert(api->create(&d,&extra)==0);
    uint64_t gpu_deadline=appthreads_clock()+2000000;
    while(!__atomic_load_n(&gpu_complete,__ATOMIC_ACQUIRE)) {
        assert(appthreads_clock()<gpu_deadline);sched_yield();
    }
    assert(api->join(extra,&result,2000000)==0 && result==42 && gpu_calls==2);
    assert(api->abi_minor>=6 && caps.flags&PIN_THREAD_GPU_CSD);
    assert(api->abi_minor>=5 && caps.flags&PIN_THREAD_GPU_WAIT);
    assert(api->gpu_wait(101,0)==PIN_E_ACCES);
    gpu_test_mode=1;d.entry=gpu_sleep_worker;d.arg=0;
    __atomic_store_n(&gpu_complete,0,__ATOMIC_RELEASE);
    assert(!api->create(&d,&extra));assert(!api->join(extra,&result,2000000) && result==42);
    d.arg=(void*)1;unsigned before_parks=gpu_parks;
    assert(!api->create(&d,&extra));gpu_deadline=appthreads_clock()+2000000;
    while(__atomic_load_n(&gpu_parks,__ATOMIC_ACQUIRE)==before_parks){assert(appthreads_clock()<gpu_deadline);sched_yield();}
    __atomic_store_n(&gpu_complete,1,__ATOMIC_RELEASE);appthreads_gpu_notify();
    assert(!api->join(extra,&result,2000000) && result==42);
    // Completion before arming must not park indefinitely or need main pumping.
    __atomic_store_n(&gpu_complete,0,__ATOMIC_RELEASE);d.arg=(void*)2;before_parks=gpu_parks;
    assert(!api->create(&d,&extra));assert(!api->join(extra,&result,2000000) && result==42 && gpu_parks==before_parks);
    // Pause/resume and cancellation retain their lifecycle checkpoints.
    __atomic_store_n(&gpu_complete,0,__ATOMIC_RELEASE);d.arg=(void*)1;before_parks=gpu_parks;
    assert(!api->create(&d,&extra));gpu_deadline=appthreads_clock()+2000000;
    while(__atomic_load_n(&gpu_parks,__ATOMIC_ACQUIRE)==before_parks){assert(appthreads_clock()<gpu_deadline);sched_yield();}
    appthreads_pause((struct prog *)&dummy_owner);appthreads_resume((struct prog *)&dummy_owner);
    appthreads_stop((struct prog *)&dummy_owner);gpu_test_mode=0;
    assert(!api->tls_set(&tls_markers[0]));
    int64_t invalid;
    assert(api->main_call(NULL,NULL,&invalid) == PIN_E_INVAL);
    assert(api->main_call(main_callback,NULL,NULL) == PIN_E_INVAL);
    // Pause/cancel a queued request without running stale user callbacks.
    unsigned before_callbacks = callback_count;
    ready = 0; d.stack = stacks[0]; d.entry = pending_call_worker; d.tls = &tls_markers[1];
    assert(api->create(&d,&extra) == 0); wait_ready(1);
    appthreads_pause((struct prog *)&dummy_owner);
    appthreads_dispatch(); assert(callback_count == before_callbacks);
    appthreads_stop((struct prog *)&dummy_owner);
    assert(api->tls_set(&tls_markers[0]) == 0);
    appthreads_dispatch(); assert(callback_count == before_callbacks);
    uint64_t input = 77;
    assert(api->main_call(main_callback,&input,&invalid) == 0);
    assert((uint64_t)invalid == (input ^ UINT64_C(0xfedcba9876543210)));
    jobs=appthreads_loading_table(sizeof(*jobs));assert(jobs && !appthreads_loading_table(sizeof(*jobs)+1));
    struct pin_loading_desc desc={.size=sizeof(desc),.flags=PIN_LOADING_CANCELABLE,.title="Shader loading",.stage="Starting"};
    uint64_t job,other;assert(!jobs->begin(&desc,&job));assert(jobs->begin(&desc,&other)==PIN_E_BUSY);
    struct pin_loading_status status={.size=sizeof(status)};assert(!jobs->status(job,&status) && status.progress==-1);
    ready=0;d.stack=stacks[0];d.entry=job_worker;d.arg=&job;
    assert(!api->create(&d,&extra));assert(!jobs->attach(job,extra));wait_ready(1);
    assert(jobs->finish(job,0)==PIN_E_BUSY);
    assert(appthreads_loading_input((struct prog *)&dummy_owner,PIN_EV_KEY_DOWN,41,0));
    assert(!api->join(extra,&result,2000000));assert(!jobs->finish(job,PIN_LOADING_CANCELLED));
    assert(!jobs->status(job,&status) && status.state==PIN_LOADING_CANCELED && status.progress==375);
    assert(!jobs->begin(&desc,&other) && other!=job);assert(jobs->status(job,&status)==PIN_E_NOENT);
    struct pin_loading_update bad={.size=sizeof(bad),.progress=1001};assert(jobs->update(other,&bad)==PIN_E_INVAL);
    assert(!jobs->finish(other,PIN_E_IO));assert(!jobs->status(other,&status) && status.state==PIN_LOADING_FAILED);
    desc.flags=0;assert(!jobs->begin(&desc,&other));assert(jobs->cancel(other)==PIN_E_ACCES);
    assert(!appthreads_loading_input((struct prog *)&dummy_owner,PIN_EV_KEY_DOWN,41,0));
    assert(!jobs->finish(other,0));assert(!jobs->status(other,&status) && status.state==PIN_LOADING_DONE);
    assert(!jobs->begin(&desc,&other));appthreads_stop((struct prog *)&dummy_owner);
    assert(api->tls_set(&tls_markers[0])==0);assert(jobs->status(other,&status)==PIN_E_NOENT);
    appthreads_stop((struct prog *)&dummy_owner);
    assert(api->join(extra, NULL, 0) == PIN_E_ACCES);
    for (unsigned i=0; i<PIN_THREAD_MAX_WORKERS; i++) if (launched[i]) pthread_join(threads[i], NULL);
    for (unsigned i=0; i<2; i++) free(stacks[i]);
    puts("Native worker contracts PASS: TLS, joins, timeout, stack reuse, pause, cancellation, 10000 wait/wake races");
    puts("Main dispatch PASS: 3200 concurrent calls, TLS identity, reentrancy, pause/cancel and restart");
    puts("Loading jobs PASS: worker progress, retirement gate, cancellation, stale handles, failures and owner teardown");
    puts("GPU event waits PASS: timeout, completion wake, poll-to-park race, pause/resume and cancellation");
}
