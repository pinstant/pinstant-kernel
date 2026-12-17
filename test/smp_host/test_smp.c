// test_smp.c - host test of the SMP stage 2 primitives (spin.c, smpcall.c,
// chore.c): two OS threads play core 0 and core 1. GPL-2.0-or-later.
//
// x86 is more strongly ordered than the A72, so this proves the logic
// (exclusion, no lost or reordered calls, consistent seqlock reads, order
// checks), not the barriers; the Pi self-test in step 2 covers those.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "spin.h"
#include "smpcall.h"
#include "chore.h"

#ifdef _WIN32
#include <windows.h>
typedef HANDLE thr_t;
static DWORD WINAPI tramp(LPVOID a) { void (**f)(void) = a; (*f)(); return 0; }
static thr_t thr_start(void (**f)(void)) { return CreateThread(NULL, 0, tramp, f, 0, NULL); }
static void thr_join(thr_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
#else
#include <pthread.h>
typedef pthread_t thr_t;
static void *tramp(void *a) { void (**f)(void) = a; (*f)(); return NULL; }
static thr_t thr_start(void (**f)(void)) { pthread_t t; pthread_create(&t, NULL, tramp, f); return t; }
static void thr_join(thr_t t) { pthread_join(t, NULL); }
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void run2(void (*a)(void), void (*b)(void))
{
    static void (*fa)(void), (*fb)(void);
    fa = a; fb = b;
    thr_t x = thr_start(&fa), y = thr_start(&fb);
    thr_join(x);
    thr_join(y);
}

// ---- 1. exclusion ------------------------------------------------------------
#define N_INC 2000000
static volatile uint64_t counter;
static void inc_core(uint32_t c)
{
    spin_host_core = c;
    for (int i = 0; i < N_INC; i++) {
        spin_lock(L_NET);
        counter = counter + 1;                  // not atomic: the lock must make it so
        spin_unlock(L_NET);
    }
}
static void inc0(void) { inc_core(0); }
static void inc1(void) { inc_core(1); }

// irqsave variant on two locks in order
static volatile uint64_t c2;
static void nest_core(uint32_t c)
{
    spin_host_core = c;
    for (int i = 0; i < N_INC / 4; i++) {
        spin_lock(L_FS);
        uint64_t d = spin_lock_irqsave(L_AUD);
        c2 = c2 + 1;
        spin_unlock_irqrestore(L_AUD, d);
        spin_unlock(L_FS);
    }
}
static void nest0(void) { nest_core(0); }
static void nest1(void) { nest_core(1); }

// ---- 2. rings ----------------------------------------------------------------
#define N_CALLS 300000
static uint32_t next_expected, got, bad_order;
static struct smp_reply replies[SMP_RING_SLOTS * 2];
static void call_fn(void *arg, struct smp_reply *r)
{
    uint32_t v = (uint32_t)(uintptr_t)arg;
    if (v != next_expected) bad_order++;
    next_expected = v + 1;
    got++;
    if (r) r->rc = (int)v;
}
static volatile int prod_done;
static uint32_t reply_bad;
static void producer1(void)                      // core 1 -> core 0 (os_calls)
{
    spin_host_core = 1;
    for (uint32_t i = 0; i < N_CALLS; i++) {
        struct smp_reply *r = NULL;
        if (i % 1000 == 0) r = &replies[0];
        while (smp_post(&os_calls, call_fn, (void *)(uintptr_t)i, r) < 0) { }
        if (r) {
            if (!smp_reply_wait(r, 5000000) || r->rc != (int)i) reply_bad++;
        }
    }
    __atomic_store_n(&prod_done, 1, __ATOMIC_RELEASE);
}
static void consumer0(void)
{
    spin_host_core = 0;
    while (!__atomic_load_n(&prod_done, __ATOMIC_ACQUIRE) || smp_ring_pending(&os_calls))
        smp_drain(&os_calls, 7);
}

// ---- 3. seqlock --------------------------------------------------------------
#define N_SEQ 400000
static volatile int seq_stop;
static uint32_t torn, reads;
static void step_write(void)
{
    chore_status_begin();
    struct chore_status *w = chore_status_w();
    uint32_t a = w->net_changes + 1;
    w->net_changes = a;
    w->net_flags = (int32_t)(a * 3);
    w->job_done = a * 7;
    w->storage_gen = a ^ 0x5a5a5a5a;
    chore_status_end();
}
static void writer0(void)
{
    spin_host_core = 0;
    for (int i = 0; i < N_SEQ; i++) step_write();
    __atomic_store_n(&seq_stop, 1, __ATOMIC_RELEASE);
}
static void reader1(void)
{
    spin_host_core = 1;
    while (!__atomic_load_n(&seq_stop, __ATOMIC_ACQUIRE)) {
        struct chore_status s;
        chore_status_read(&s);
        uint32_t a = s.net_changes;
        if ((uint32_t)s.net_flags != a * 3 || s.job_done != a * 7 || s.storage_gen != (a ^ 0x5a5a5a5a)) {
            if (a) torn++;
        }
        reads++;
    }
}

// ---- 4. chore pass -----------------------------------------------------------
static int ran_a, ran_b;
static void step_a(void) { ran_a++; }
static void step_b(void) { ran_b++; }
static int inline_ran;
static void inline_fn(void *arg, struct smp_reply *r) { (void)arg; inline_ran++; if (r) r->rc = 42; }

int main(void)
{
    // not live: everything is a no-op, and calls run inline
    spin_host_core = 1;
    spin_lock(L_FS);
    spin_lock(L_FS);                             // no recursion check while not live
    spin_unlock(L_FS);
    spin_unlock(L_FS);
    CHECK(spin_violations == 0, "not live: violations %u", spin_violations);
    struct smp_reply r0;
    CHECK(smp_call_on(&fg_calls, inline_fn, NULL, &r0) == 0 && inline_ran == 1 && smp_reply_done(&r0) && r0.rc == 42,
          "not live: smp_call_on runs inline");

    spin_go_live();

    // 1. exclusion
    run2(inc0, inc1);
    CHECK(counter == 2ull * N_INC, "counter %llu want %llu", (unsigned long long)counter, 2ull * N_INC);
    run2(nest0, nest1);
    CHECK(c2 == 2ull * (N_INC / 4), "nested counter %llu", (unsigned long long)c2);
    CHECK(spin_violations == 0, "violations after clean runs: %u", spin_violations);
    CHECK(L_NET->taken == 2u * N_INC, "taken %u", L_NET->taken);

    // order, recursion, foreign unlock, trylock, release_core
    spin_host_core = 0;
    uint32_t v0 = spin_violations;
    spin_lock(L_LOG);
    spin_lock(L_FS);                             // FS after LOG: wrong order
    CHECK(spin_violations == v0 + 1, "order violation counted");
    spin_unlock(L_FS);
    spin_unlock(L_LOG);
    v0 = spin_violations;
    spin_lock(L_NET);
    spin_lock(L_NET);                            // recursion: counted, no deadlock
    CHECK(spin_violations == v0 + 1, "recursion counted");
    spin_unlock(L_NET);                          // the inner one: still held
    CHECK(spin_held_by_me(L_NET), "outer hold survives the inner unlock");
    spin_unlock(L_NET);
    CHECK(!spin_held_by_me(L_NET) && L_NET->v == 0, "released");
    spin_lock(L_AUD);
    spin_host_core = 1;
    v0 = spin_violations;
    CHECK(!spin_trylock(L_AUD), "trylock fails while core 0 holds it");
    spin_unlock(L_AUD);                         // not ours
    CHECK(spin_violations == v0 + 1 && L_AUD->v == 1, "foreign unlock refused");
    CHECK(spin_release_core(0) == 1 && L_AUD->v == 0, "release_core drops core 0's lock");
    CHECK(spin_trylock(L_AUD), "trylock after release");
    spin_unlock(L_AUD);
    spin_host_core = 0;
    spin_lock(L_NET);                            // core 0's held mask was reset: no false order violation
    v0 = spin_violations;
    spin_lock(L_FS);
    CHECK(spin_violations == v0, "NET then FS is in order");
    spin_unlock(L_FS);
    spin_unlock(L_NET);
    // bounded: gives up while the other core holds it
    spin_host_core = 1;
    spin_lock(L_LOG);
    spin_host_core = 0;
    CHECK(spin_lock_for(L_LOG, 3000) == 0, "spin_lock_for gives up");
    spin_host_core = 1;
    spin_unlock(L_LOG);
    spin_host_core = 0;
    CHECK(spin_lock_for(L_LOG, 3000) == 1 && spin_held_by_me(L_LOG), "spin_lock_for takes a free lock");
    spin_unlock(L_LOG);

    // 2. rings
    run2(producer1, consumer0);
    CHECK(got == N_CALLS, "calls run %u want %u", got, N_CALLS);
    CHECK(bad_order == 0, "out of order %u", bad_order);
    CHECK(reply_bad == 0, "bad replies %u", reply_bad);
    // full ring
    spin_host_core = 1;
    int posted = 0;
    uint32_t full0 = os_calls.full;
    while (smp_post(&os_calls, call_fn, (void *)(uintptr_t)(next_expected + posted), NULL) == 0) posted++;
    CHECK(posted == SMP_RING_SLOTS, "ring holds %d want %d", posted, SMP_RING_SLOTS);
    CHECK(os_calls.full == full0 + 1, "full counted");
    spin_host_core = 0;
    CHECK(smp_drain(&os_calls, 100) == SMP_RING_SLOTS && bad_order == 0, "drain a full ring in order");
    // timeout: nobody drains
    spin_host_core = 1;
    static struct smp_reply rt;
    smp_post(&os_calls, call_fn, (void *)(uintptr_t)next_expected, &rt);
    CHECK(smp_reply_wait(&rt, 2000) == 0, "reply wait times out");
    spin_host_core = 0;
    smp_drain(&os_calls, 1);
    CHECK(smp_reply_done(&rt), "late reply still lands");
    // smp_call_on: on the consumer core it runs inline even when live
    spin_host_core = 1;
    inline_ran = 0;
    smp_call_on(&fg_calls, inline_fn, NULL, NULL);
    CHECK(inline_ran == 1 && smp_ring_pending(&fg_calls) == 0, "call_on inline on the consumer");
    spin_host_core = 0;
    smp_call_on(&fg_calls, inline_fn, NULL, NULL);
    CHECK(inline_ran == 1 && smp_ring_pending(&fg_calls) == 1, "call_on posts from the other core");
    spin_host_core = 1;
    smp_drain(&fg_calls, 4);
    CHECK(inline_ran == 2, "fg call ran on core 1");

    // 3. seqlock
    run2(writer0, reader1);
    CHECK(torn == 0, "torn reads %u of %u", torn, reads);
    printf("smp: seqlock %u reads during %d writes, none torn\n", reads, N_SEQ);

    // 4. chore pass, json, the watchdog gate
    spin_host_core = 0;
    chore_add("a", step_a);
    chore_add("b", step_b);
    for (int i = 0; i < 10; i++) chore_pass();
    CHECK(ran_a == 10 && ran_b == 10, "steps ran %d %d", ran_a, ran_b);
    char js[1024];
    chore_json(js, sizeof js);
    CHECK(strstr(js, "\"name\":\"a\"") && strstr(js, "\"locks\":{\"fg\"") && strstr(js, "\"net\"") && strstr(js, "\"mbox\"") && strstr(js, "\"violations\":"), "json: %s", js);
    printf("smp: %s\n", js);
    CHECK(!chore_fg_alive(100000, 0), "no beat yet: not alive");
    CHECK(chore_fg_alive(100000, 100000 - 29999), "beat 29.999 s ago: alive");
    CHECK(!chore_fg_alive(100000, 100000 - 30000), "beat 30 s ago: dead");
    chore_moved = 0;
    spin_host_core = 1;
    CHECK(!chore_fg_skip(CH_NET), "not moved: the foreground runs it");
    chore_moved = CH_NET;
    CHECK(chore_fg_skip(CH_NET) && !chore_fg_skip(CH_WIFI), "moved: the foreground skips only that one");
    spin_host_core = 0;
    CHECK(!chore_fg_skip(CH_NET), "core 0 never skips");
    // the order: NET -> FS -> USB -> MBOX -> LOG is fine; NET after FS is not
    v0 = spin_violations;
    spin_lock(L_NET); spin_lock(L_FS); spin_lock(L_USB); spin_lock(L_MBOX); spin_lock(L_LOG);
    spin_unlock(L_LOG); spin_unlock(L_MBOX); spin_unlock(L_USB); spin_unlock(L_FS); spin_unlock(L_NET);
    CHECK(spin_violations == v0, "NET FS USB MBOX LOG in order");
    spin_lock(L_FS); spin_lock(L_NET); spin_unlock(L_NET); spin_unlock(L_FS);
    CHECK(spin_violations == v0 + 1, "NET after FS counted");
    chore_fg_beat();
    CHECK(chore_fg_beat_ms() != 0, "beat stored");

    if (fails) { printf("smp: %d FAILED\n", fails); return 1; }
    printf("smp: all passed (%d increments per core, %d calls)\n", N_INC, N_CALLS);
    return 0;
}
