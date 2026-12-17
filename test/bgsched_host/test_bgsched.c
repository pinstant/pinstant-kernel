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

static void t_victim(void)
{
    int e[4] = { 1, 1, 0, 1 };
    uint64_t u[4] = { 500, 200, 100, 300 };
    CHECK(bg_victim(e, u, 4) == 1);                 // oldest evictable; slot 2 is busy (older but not evictable)
    e[1] = 0;
    CHECK(bg_victim(e, u, 4) == 3);
    int none[4] = { 0, 0, 0, 0 };
    CHECK(bg_victim(none, u, 4) == -1);             // all playing / in a session: no room
    CHECK(bg_may_evict_for(0, 0) == 1);             // a new app may make room
    CHECK(bg_may_evict_for(1, 0) == 0);             // an evicted one waits: no ping-pong
    CHECK(bg_may_evict_for(1, 1) == 1);             // ... unless its UI asked for it
}

// The background pool: 4 MB granules over 0x1400_0000 (128 MB; the old pak
// range joined it in OS 7.2) and
// 0x3000_0000..ARM RAM end, declared sizes, LRU eviction sparing players.
static void t_pool(void)
{
    struct bgpool p;
    struct bgpool q; bgpool_init(&q, 0x3B400000ULL);                       // 4 GB Pi 400, gpu_mem=64
    CHECK(q.n == 77 && bgpool_free(&q) == 77);                               // 128 MB + 180 MB
    CHECK(q.addr[0] == 0x14000000ULL && q.addr[31] == 0x1BC00000ULL && q.addr[32] == 0x30000000ULL && q.addr[76] == 0x3B000000ULL);
    bgpool_init(&q, 0x3B500000ULL); CHECK(q.n == 77);                        // a ragged end: whole granules only
    bgpool_init(&q, 0x40000000ULL); CHECK(q.n == 32 + 48);                    // never past 0x3C00_0000
    bgpool_init(&p, 0x37400000ULL);                 // a smaller high region: 32 + 29 = 61 granules
    CHECK(p.n == 61 && bgpool_free(&p) == 61);
    CHECK(bgpool_granules(0) == 8 && bgpool_granules(32) == 8 && bgpool_granules(6) == 2 && bgpool_granules(1) == 1 && bgpool_granules(500) == 16);

    enum { R = 8 };
    int ev[R]; uint64_t used[R]; uint32_t vic;
    for (int r = 0; r < R; r++) { ev[r] = 1; used[r] = 0; }
    // seven 32 MB apps: four in the low region, three in the high one
    for (int r = 0; r < 7; r++) {
        int f = bgpool_place(&p, 8, ev, used, R, &vic);
        CHECK(f >= 0 && vic == 0);
        bgpool_claim(&p, f, 8, r); used[r] = 100 + (uint64_t)r;
    }
    CHECK(bgpool_free(&p) == 5);
    // a 20 MB app fits the 5 left; a 32 MB one must evict
    int f = bgpool_place(&p, 5, ev, used, R, &vic); CHECK(f == 56 && vic == 0);
    used[0] = 1;                                    // record 0 is the oldest, but it plays: not evictable
    ev[0] = 0;
    f = bgpool_place(&p, 8, ev, used, R, &vic);
    CHECK(f >= 0 && vic && !(vic & 1));             // never the player
    CHECK(vic == 1u << 1);                          // the least recently used of the rest (record 1, used at 101)
    // 64 MB: two neighbours, the pair whose newer member is the oldest
    f = bgpool_place(&p, 16, ev, used, R, &vic);
    CHECK(f >= 0 && __builtin_popcount(vic) >= 1 && !(vic & 1));
    uint64_t newest = 0; for (int r = 0; r < R; r++) if (vic >> r & 1 && used[r] > newest) newest = used[r];
    CHECK(newest == 102);                           // records 1+2 (101, 102), neighbours in the low region; not later ones
    // nothing evictable: no room, nothing evicted
    int none[R] = {0};
    CHECK(bgpool_place(&p, 8, none, used, R, &vic) == -1 && vic == 0);
    // never across the two regions: free the low region's tail and the high one's head
    bgpool_release(&p, 3);                          // granules 24..31 (the low tail)
    bgpool_release(&p, 4);                          // granules 32..39 (the high head)
    f = bgpool_place(&p, 16, none, used, R, &vic);
    CHECK(f == -1);                                 // 16 free granules, but split at 0x1C00_0000 / 0x3000_0000
    f = bgpool_place(&p, 8, none, used, R, &vic); CHECK(f == 24 && vic == 0);

    // churn: 2000 loads of random sizes; no overlap, players never evicted
    bgpool_init(&p, 0x3B400000ULL);
    uint32_t seed = 12345; int live[R] = {0}; unsigned gr[R] = {0}; int playing[R] = {0};
    uint64_t now = 1000; int evictions = 0, refused = 0, player_lost = 0;
    for (int it = 0; it < 2000; it++) {
        seed = seed * 1103515245u + 12345u;
        unsigned need = bgpool_granules((int)(seed >> 8) % 70);
        int rec = -1;
        for (int r = 0; r < R; r++) if (!live[r]) { rec = r; break; }
        for (int r = 0; r < R; r++) { ev[r] = live[r] && !playing[r]; }
        int fr = bgpool_place(&p, need, ev, used, R, &vic);
        if (fr < 0) { refused++; continue; }
        if (rec < 0 && !vic) { int v = bg_victim(ev, used, R); if (v < 0) { refused++; continue; } vic = 1u << v; }
        for (int r = 0; r < R; r++) if (vic >> r & 1) {
            if (playing[r]) player_lost++;
            bgpool_release(&p, r); live[r] = 0; evictions++; if (rec < 0) rec = r;
        }
        fr = bgpool_place(&p, need, none, used, R, &vic);
        CHECK(fr >= 0 && vic == 0);
        if (fr < 0) continue;
        bgpool_claim(&p, fr, need, rec); live[rec] = 1; gr[rec] = need; used[rec] = now++;
        playing[rec] = (seed >> 20) % 4 == 0;
        for (int r = 0; r < R; r++) if (live[r] && (seed >> (r + 3)) % 3 == 0) used[r] = now++;   // in use
        for (int r = 0; r < R; r++) if (live[r] && r != rec && (seed >> (r + 11)) % 4 == 0) playing[r] = 0;   // playback stops
        unsigned held = 0;
        for (int r = 0; r < R; r++) if (live[r]) {
            unsigned c = 0; int first = -1;
            for (unsigned k = 0; k < p.n; k++) if (p.owner[k] == r) { if (first < 0) first = (int)k; c++; }
            CHECK(c == gr[r]);
            for (unsigned k = (unsigned)first + 1; k < (unsigned)first + c; k++) CHECK(p.addr[k] == p.addr[k-1] + BGPOOL_GRANULE);
            held += c;
        }
        CHECK(held + bgpool_free(&p) == p.n);
    }
    CHECK(player_lost == 0 && evictions > 100);
    printf("pool: 77 granules (308 MB); churn: %d evictions, %d refused (players only), 0 players evicted\n", evictions, refused);
}

int main(void)
{
    t_pool();
    t_victim();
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
