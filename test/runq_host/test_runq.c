// test_runq.c - the turn-taking policy with a made-up clock: a simulated
// core runs whatever runq_pick says until runq_deadline or until the entry
// stops by itself. GPL-2.0-or-later. Agent D.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "runq.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

// What each entry does when it is given the core.
enum kind { NONE, FRAMES, BUSY, YIELDER };
struct actor {
    enum kind kind;
    uint64_t work_us, period_us;     // FRAMES: work_us of work, then wait for the next multiple of period_us
    uint64_t left;                   // work left in this frame
    uint64_t frames, late, max_wait; // FRAMES: frames finished, those that missed their period, longest ready-to-run delay
    uint64_t ready_at;
    uint64_t slice;                  // YIELDER: runs this long then yields
};
static struct actor a[RUNQ_MAX];
static struct runq q;
static uint64_t now;

static void sim(uint64_t until)
{
    while (now < until) {
        int i = runq_pick(&q, now);
        if (i < 0) {
            uint64_t w = runq_next_wake(&q);
            now = w == RUNQ_NEVER || w > until ? until : w;
            continue;
        }
        struct actor *x = &a[i];
        if (x->kind == FRAMES && x->left == x->work_us && now - x->ready_at > x->max_wait) x->max_wait = now - x->ready_at;
        uint64_t dl = runq_deadline(&q, now);
        uint64_t want = x->kind == FRAMES ? x->left : x->kind == YIELDER ? x->slice : RUNQ_NEVER;
        uint64_t end = now + want < now ? RUNQ_NEVER : now + want;
        int preempted = 0;
        if (dl < end) { end = dl; preempted = 1; }
        if (end > until) { end = until; preempted = 1; }
        if (end < now) end = now;
        uint64_t ran = end - now;
        now = end;
        if (x->kind == FRAMES) {
            x->left -= ran;
            if (!x->left) {
                uint64_t next = (now / x->period_us + 1) * x->period_us;
                if (now > x->ready_at + x->period_us) x->late++;
                x->frames++;
                x->left = x->work_us;
                x->ready_at = next;
                runq_stopped(&q, now, 0);
                runq_block(&q, i, next);
                continue;
            }
        }
        runq_stopped(&q, now, preempted);
        if (!ran && preempted && dl <= now && runq_pick(&q, now) == i) {     // would spin: a policy bug
            runq_stopped(&q, now, 0);
            CHECK(!"no progress");
            return;
        }
        else if (!ran && preempted) { if (q.running >= 0) runq_stopped(&q, now, 0); }
    }
}

static void reset(void)
{
    memset(a, 0, sizeof a);
    runq_init(&q);
    now = 1000;
}

int main(void)
{
    // 1. A game in front, the dashboard parked: its workers have the core, in turn, never preempted.
    reset();
    runq_add(&q, 0, 0); runq_block(&q, 0, RUNQ_NEVER);            // the system context, parked
    for (int i = 1; i <= 3; i++) { runq_add(&q, i, 1); a[i].kind = YIELDER; a[i].slice = 700; }
    sim(1000 + 2100000);
    CHECK(q.e[0].turns == 0 && q.preempts == 0 && q.floors == 0);
    CHECK(q.e[1].turns == 1000 && q.e[2].turns == 1000 && q.e[3].turns == 1000);
    CHECK(q.e[1].run_us + q.e[2].run_us + q.e[3].run_us == 2100000);

    // 2. The dashboard in front at 60 Hz (6 ms of work a frame); a minified game's worker that never yields.
    reset();
    runq_add(&q, 0, 1); a[0].kind = FRAMES; a[0].work_us = a[0].left = 6000; a[0].period_us = 16667; a[0].ready_at = now;
    runq_add(&q, 1, 0); a[1].kind = BUSY;
    sim(1000 + 10 * 1000000);
    CHECK(a[0].frames >= 598 && a[0].late == 0);                    // every frame on time
    CHECK(a[0].max_wait == 0);                                      // the worker is off the core the moment the frame is due
    CHECK(q.e[1].run_us > 6300000 && q.e[1].run_us < 6500000);      // and gets the other ~64 %
    CHECK(q.floors == 0);                                           // the floor was never needed

    // 3. The dashboard busy without a break (loading): the worker still gets its floor, about 1 ms in 21.
    reset();
    runq_add(&q, 0, 1); a[0].kind = BUSY;
    runq_add(&q, 1, 0); a[1].kind = BUSY;
    sim(1000 + 2100000);
    CHECK(q.floors >= 99 && q.floors <= 100);
    CHECK(q.e[1].run_us >= 99000 && q.e[1].run_us <= 100000);
    CHECK(q.e[0].run_us >= 2000000);

    // 4. Two low workers under a busy dashboard share the floor in turn.
    reset();
    runq_add(&q, 0, 1); a[0].kind = BUSY;
    runq_add(&q, 1, 0); a[1].kind = BUSY;
    runq_add(&q, 2, 0); a[2].kind = BUSY;
    sim(1000 + 2100000);
    CHECK(q.e[1].turns > 40 && q.e[2].turns > 40);
    CHECK((q.e[1].turns > q.e[2].turns ? q.e[1].turns - q.e[2].turns : q.e[2].turns - q.e[1].turns) <= 1);
    CHECK(q.e[1].run_us + q.e[2].run_us >= 99000 && q.e[1].run_us + q.e[2].run_us <= 100000);

    // 5. A full list: the system context and eight workers, high ones first, each low one served.
    reset();
    runq_add(&q, 0, 1); a[0].kind = FRAMES; a[0].work_us = a[0].left = 4000; a[0].period_us = 16667; a[0].ready_at = now;
    for (int i = 1; i < RUNQ_MAX; i++) { runq_add(&q, i, 0); a[i].kind = YIELDER; a[i].slice = 500; }
    sim(1000 + 5 * 1000000);
    CHECK(a[0].late == 0 && a[0].frames >= 298);
    uint64_t lo = RUNQ_NEVER, hi = 0;
    for (int i = 1; i < RUNQ_MAX; i++) { if (q.e[i].turns < lo) lo = q.e[i].turns; if (q.e[i].turns > hi) hi = q.e[i].turns; }
    CHECK(lo > 0 && hi - lo <= 1);                                   // nobody passed over twice

    // 6. The front changes: the same entries swap class and the order of service follows.
    reset();
    runq_add(&q, 0, 1); runq_add(&q, 1, 0);
    CHECK(runq_pick(&q, now) == 0); runq_stopped(&q, now + 10, 0);
    runq_set_high(&q, 0, 0); runq_set_high(&q, 1, 1);
    CHECK(runq_pick(&q, now + 10) == 1);
    CHECK(runq_deadline(&q, now + 10) > now + 10);                   // not interrupted at once for the low one
    runq_stopped(&q, now + 20, 0);
    runq_remove(&q, 1);
    CHECK(runq_pick(&q, now + 20) == 0); runq_stopped(&q, now + 30, 0);
    // nothing ready: idle, and the next wake is the earliest timed one
    runq_block(&q, 0, now + 500);
    CHECK(runq_pick(&q, now + 30) == -1 && runq_next_wake(&q) == now + 500);
    CHECK(runq_pick(&q, now + 500) == 0);
    runq_stopped(&q, now + 510, 0);
    // a high entry woken by an event (input) while a low one runs: the low one is interrupted now
    runq_add(&q, 1, 0);
    runq_set_high(&q, 0, 1); runq_block(&q, 0, RUNQ_NEVER);
    CHECK(runq_pick(&q, now + 600) == 1);
    CHECK(runq_deadline(&q, now + 600) == RUNQ_NEVER);
    runq_wake(&q, 0);
    CHECK(runq_deadline(&q, now + 700) == now + 700);
    runq_stopped(&q, now + 700, 1);
    CHECK(runq_pick(&q, now + 700) == 0 && q.preempts == 1);
    // out-of-range indexes are ignored
    runq_add(&q, RUNQ_MAX, 1); runq_block(&q, -1, 0); runq_wake(&q, 99); runq_remove(&q, 99);

    printf("runq: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
