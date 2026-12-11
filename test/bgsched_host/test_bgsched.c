// test_bgsched.c - host test for src/kernel/bgsched.c (pure part). GPL-2.0-or-later.
// Simulates frames: the game's work per frame, the latch every 16667 us,
// and checks that ticks come every 10 frames with 2 ms, spare time only
// when there is real headroom, and that a slice never runs past the
// margin before the next vblank (the game's next frame is never late).
#include <stdio.h>
#include <string.h>
#include "bgsched.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void t_headroom(void)
{
    struct bg_cfg c;
    bg_cfg_default(&c);
    CHECK(bg_headroom_us(&c, 1000, 0) == 0);                    // no latch yet
    CHECK(bg_headroom_us(&c, 100000, 100000) == 16667);         // right after a latch
    CHECK(bg_headroom_us(&c, 110000, 100000) == 6667);
    CHECK(bg_headroom_us(&c, 120000, 100000) == 13334);         // missed one: the vblank after
    CHECK(bg_headroom_us(&c, 100000 + 9 * 16667, 100000) == 0); // stale
    CHECK(bg_headroom_us(&c, 90000, 100000) == 0);              // clock behind the latch
}

static void t_plan_basic(void)
{
    struct bg_cfg c;
    struct bg_acct a;
    bg_cfg_default(&c);
    memset(&a, 0, sizeof a);
    int kind, ticks = 0;
    // a light game (5 ms of work): 11.7 ms headroom -> base ticks exactly every 10 frames
    for (int f = 1; f <= 100; f++) {
        uint32_t b = bg_plan(&c, &a, 16667 - 5000, &kind);
        if (kind == BG_BASE) { CHECK(b == 2000); CHECK(f % 10 == 0); ticks++; bg_account(&c, &a, kind, 300, 0, 0); }
        else CHECK(b == 0);                                       // wants no more: no spare
    }
    CHECK(ticks == 10 && a.ticks == 10 && a.cpu_us == 3000 && a.overruns == 0);
}

static void t_spare(void)
{
    struct bg_cfg c;
    struct bg_acct a;
    bg_cfg_default(&c);
    memset(&a, 0, sizeof a);
    int kind;
    a.wants_more = 1;
    // 11 ms headroom: (11000 - 1500) / 2 = 4750 -> capped at 4000
    uint32_t b = bg_plan(&c, &a, 11000, &kind);
    CHECK(kind == BG_SPARE && b == 4000);
    bg_account(&c, &a, kind, b, 1, 1);                            // preempted at the end of a spare slice: no overrun
    CHECK(a.overruns == 0 && a.spare_slices == 1 && a.spare_us == 4000 && a.wants_more);
    // 4 ms headroom: (4000 - 1500) / 2 = 1250
    b = bg_plan(&c, &a, 4000, &kind);
    CHECK(kind == BG_SPARE && b == 1250);
    // near budget (2.3 ms left): 400 < 500 minimum -> nothing
    b = bg_plan(&c, &a, 2300, &kind);
    CHECK(kind == BG_NONE && b == 0);
    // no headroom at all
    b = bg_plan(&c, &a, 0, &kind);
    CHECK(kind == BG_NONE && b == 0);
    // finished: no more spare
    a.wants_more = 0;
    b = bg_plan(&c, &a, 16000, &kind);
    CHECK(kind == BG_NONE && b == 0);
}

static void t_heavy_game(void)
{
    // a game at 13 ms of 16.7: 3.6 ms headroom -> usable 1.07 ms < 2 ms, so
    // the base tick waits, then is forced after 10 more frames out of the raw
    // headroom (3.6 >= 2 + 0.3); never any spare time
    struct bg_cfg c;
    struct bg_acct a;
    bg_cfg_default(&c);
    memset(&a, 0, sizeof a);
    int kind, base = 0, forced = 0, spare = 0, last = 0, maxgap = 0;
    for (int f = 1; f <= 200; f++) {
        uint32_t b = bg_plan(&c, &a, 16667 - 13000, &kind);
        if (kind == BG_SPARE) spare++;
        if (kind == BG_BASE) base++;
        if (kind == BG_FORCED) { forced++; CHECK(b == 2000); if (f - last > maxgap) maxgap = f - last; last = f; }
        if (kind != BG_NONE) bg_account(&c, &a, kind, 500, 0, 0);
    }
    CHECK(spare == 0 && base == 0 && forced == 10 && a.forced == 10 && a.starved == 0);
    CHECK(maxgap == 20);                                          // due at 10, forced 10 frames later
    // a game at 15.5 ms: 1.2 ms left is never enough for 2 ms: it starves
    // (the game's frame comes first) unless force_late_ok
    memset(&a, 0, sizeof a);
    forced = 0;
    for (int f = 1; f <= 200; f++) if (bg_plan(&c, &a, 16667 - 15500, &kind)) forced++;
    CHECK(forced == 0 && a.starved == 190 - 9);
    c.force_late_ok = 1;
    memset(&a, 0, sizeof a);
    for (int f = 1; f <= 200; f++) if (bg_plan(&c, &a, 16667 - 15500, &kind)) { forced++; bg_account(&c, &a, kind, 300, 0, 0); }
    CHECK(forced == 10);
}

static void t_overrun_park(void)
{
    struct bg_cfg c;
    struct bg_acct a;
    bg_cfg_default(&c);
    memset(&a, 0, sizeof a);
    int kind, parked = 0, slices = 0;
    for (int f = 1; f <= 200 && !parked; f++) {
        uint32_t b = bg_plan(&c, &a, 12000, &kind);
        if (kind == BG_BASE) { slices++; parked = bg_account(&c, &a, kind, b + 30, 1, 0); }   // a busy loop: always preempted
    }
    CHECK(parked && a.parked && slices == 5 && a.overruns == 5 && a.max_us == 2030);
    CHECK(bg_plan(&c, &a, 16000, &kind) == 0 && kind == BG_NONE);   // parked: never again
    // a single overrun between good ticks does not park
    memset(&a, 0, sizeof a);
    for (int i = 0; i < 20; i++) {
        CHECK(bg_account(&c, &a, BG_BASE, 2000, i % 2 == 0, 0) == 0);
    }
    CHECK(!a.parked && a.overruns == 10);
}

static void t_next(void)
{
    int u[3] = { 1, 0, 1 };
    CHECK(bg_next(u, 3, -1) == 0);
    CHECK(bg_next(u, 3, 0) == 2);
    CHECK(bg_next(u, 3, 2) == 0);
    int z[2] = { 0, 0 };
    CHECK(bg_next(z, 2, -1) == -1);
}

// Whole-frame simulation: the game renders for work_us, then presents; the
// slice (if any) runs before the flip. Check the flip still makes the vblank.
// mode 0: light (400 us, done); 1: busy but well-behaved (1.8 ms of each
// base tick, then all the spare time it is given); 2: runaway (never returns).
static void t_simulate(uint32_t work_us, int busy)
{
    struct bg_cfg c;
    struct bg_acct a;
    bg_cfg_default(&c);
    memset(&a, 0, sizeof a);
    uint64_t latch = 1000000, missed = 0, forced_late = 0, used_total = 0;
    int kind;
    for (int f = 0; f < 600; f++) {
        uint64_t now = latch + work_us;                          // game done, presenting
        uint32_t b = bg_plan(&c, &a, bg_headroom_us(&c, now, latch), &kind);
        if (b) {
            uint32_t used = busy == 0 ? (b < 400 ? b : 400) : busy == 1 && kind != BG_SPARE ? 1800 : b;
            int pre = busy == 2 || (busy == 1 && kind == BG_SPARE);
            now += used;
            used_total += used;
            bg_account(&c, &a, kind, used, pre, busy != 0);
        }
        uint64_t vblank = latch + c.frame_us;
        if (now > vblank) { if (kind == BG_FORCED) forced_late++; else missed++; }   // only a forced tick may cost a frame
        latch = now > vblank ? vblank + c.frame_us : vblank;
    }
    printf("  game %5u us/frame, %s app: %llu slices, %llu ticks (%llu forced), %llu spare, cpu %llu ms, parked %d, late frames %llu (forced late %llu)\n",
           work_us, busy == 0 ? "light  " : busy == 1 ? "busy   " : "runaway", (unsigned long long)a.slices, (unsigned long long)a.ticks,
           (unsigned long long)a.forced, (unsigned long long)a.spare_slices, (unsigned long long)(used_total / 1000),
           a.parked, (unsigned long long)missed, (unsigned long long)forced_late);
    CHECK(missed == 0 && forced_late == 0);
    CHECK(busy == 2 && a.slices ? a.parked : !a.parked);
}

int main(void)
{
    t_headroom();
    t_plan_basic();
    t_spare();
    t_heavy_game();
    t_overrun_park();
    t_next();
    for (uint32_t w = 2000; w <= 16000; w += 3500) { t_simulate(w, 0); t_simulate(w, 1); t_simulate(w, 2); }
    printf(fails ? "bgsched host: %d FAILED\n" : "bgsched host: all pass\n", fails);
    return fails != 0;
}
