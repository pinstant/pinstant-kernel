// test_fg.c - the foreground lock: two threads stand for core 1 (the game)
// and core 3 (the dashboard). GPL-2.0-or-later. Agent D.
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
#include "spin.h"
#include "fg.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// "Foreground state": written without any atomics. Only the lock keeps it right.
static volatile uint64_t shared, inside;
static uint64_t overlaps;
#define ROUNDS 200000

static void touch(void)
{
    if (__atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST) != 1) __atomic_add_fetch(&overlaps, 1, __ATOMIC_RELAXED);
    shared = shared + 1;
    __atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST);
}

static void *core(void *arg)
{
    spin_host_core = (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < ROUNDS; i++) {
        fg_enter();
        touch();
        if ((i & 7) == 0) {                      // a callback that calls in again
            fg_enter(); touch(); fg_leave();
        }
        if ((i & 63) == 0) {                     // a wait in the middle of a call, two deep
            fg_enter();
            unsigned d = fg_wait_begin();
            // not ours here: the other core gets in
            fg_wait_end(d);
            touch();
            fg_leave();
        }
        fg_leave();
        if ((i & 15) == 0 && fg_try_enter()) { touch(); fg_leave(); }   // an interrupt handler
    }
    return 0;
}

int main(void)
{
    // before it is live: nothing is taken, nothing is counted
    spin_host_core = 1;
    fg_enter(); CHECK(fg_depth() == 0); fg_leave();
    CHECK(fg_wait_begin() == 0);
    CHECK(fg_try_enter() == 1); fg_leave();
    CHECK(fg_stats.enters == 0 && fg_stats.violations == 0);

    spin_go_live();
    fg_go_live();
    // one core: depth, re-entry, a wait gives it up whole and gets the same depth back
    fg_enter(); CHECK(fg_depth() == 1 && spin_held_by_me(L_FG));
    fg_enter(); CHECK(fg_depth() == 2);
    unsigned d = fg_wait_begin();
    CHECK(d == 2 && fg_depth() == 0 && !spin_held_by_me(L_FG));
    fg_wait_end(d);
    CHECK(fg_depth() == 2 && spin_held_by_me(L_FG));
    fg_leave(); CHECK(fg_depth() == 1 && spin_held_by_me(L_FG));
    fg_leave(); CHECK(fg_depth() == 0 && !spin_held_by_me(L_FG));
    // misuse is refused and counted, never a deadlock or a foreign unlock
    fg_leave(); CHECK(fg_stats.violations == 1);
    fg_enter(); fg_wait_end(3); CHECK(fg_stats.violations == 2 && fg_depth() == 1); fg_leave();
    // a wait while not holding it is nothing
    CHECK(fg_wait_begin() == 0); fg_wait_end(0); CHECK(fg_depth() == 0);
    // order: it is first. Taking it under a subsystem lock is a violation the lock code counts.
    uint32_t v0 = spin_violations;
    spin_lock(L_FS); fg_enter(); CHECK(spin_violations > v0); fg_leave(); spin_unlock(L_FS);
    // ... and the usual way round is fine
    v0 = spin_violations;
    fg_enter(); spin_lock(L_FS); spin_unlock(L_FS); fg_leave();
    CHECK(spin_violations == v0);
    // another core cannot get in while it is held
    fg_enter();
    spin_host_core = 3;
    CHECK(fg_try_enter() == 0);
    spin_host_core = 1;
    fg_leave();
    spin_host_core = 3;
    CHECK(fg_try_enter() == 1); fg_leave();

    // two cores hammer it
    uint64_t before = fg_stats.violations;
    pthread_t a, b;
    pthread_create(&a, 0, core, (void *)(uintptr_t)1);
    pthread_create(&b, 0, core, (void *)(uintptr_t)3);
    pthread_join(a, 0); pthread_join(b, 0);
    uint64_t least = 2ULL * ROUNDS + 2ULL * (ROUNDS / 8) + 2ULL * (ROUNDS / 64);
    CHECK(overlaps == 0);
    CHECK(shared >= least);                      // every touch counted (the try_enter ones on top)
    CHECK(fg_stats.violations == before);
    CHECK(fg_stats.waits >= 2ULL * (ROUNDS / 64));
    char j[256];
    fg_json(j, sizeof j);
    printf("fg: %d checks, %d failed; %llu touches, %llu overlaps; %s\n", checks, fails,
           (unsigned long long)shared, (unsigned long long)overlaps, j);
    return fails ? 1 : 0;
}
