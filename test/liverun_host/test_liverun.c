// test_liverun.c - host test of liverun.c's pure part. GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "liverun.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void budget(void)
{
    const uint32_t F = 16667;
    // no latch seen yet, or the clock went back: nothing
    CHECK(liverun_budget(1000, 0, F) == 0);
    CHECK(liverun_budget(1000, 2000, F) == 0);
    // just after a latch: the rest of the frame less the margin, capped
    uint32_t b = liverun_budget(100000 + 1000, 100000, F);
    CHECK(b == LIVERUN_MAX_SLICE_US);
    b = liverun_budget(100000 + 6667, 100000, F);
    CHECK(b == 10000 - LIVERUN_MARGIN_US);
    // too close to the vblank: none (the flip must not be delayed)
    CHECK(liverun_budget(100000 + F - LIVERUN_MARGIN_US, 100000, F) == 0);
    CHECK(liverun_budget(100000 + F - LIVERUN_MARGIN_US - LIVERUN_MIN_SLICE_US, 100000, F) == 0);
    CHECK(liverun_budget(100000 + F - LIVERUN_MARGIN_US - LIVERUN_MIN_SLICE_US - 1, 100000, F) == LIVERUN_MIN_SLICE_US + 1);
    // a missed vblank: measured to the one after
    b = liverun_budget(100000 + F + 6667, 100000, F);
    CHECK(b == 10000 - LIVERUN_MARGIN_US);
    // the slice always ends before the predicted vblank
    for (uint64_t t = 0; t < 4 * F; t += 37) {
        uint32_t s = liverun_budget(500000 + t, 500000, F);
        uint64_t next = 500000 + (t / F + 1) * F;
        CHECK(s == 0 || (s >= LIVERUN_MIN_SLICE_US && 500000 + t + s + LIVERUN_MARGIN_US <= next) || s == LIVERUN_MAX_SLICE_US);
        CHECK(s <= LIVERUN_MAX_SLICE_US);
    }
    // nobody has flipped for a long time: short slices, never none
    b = liverun_budget(100000 + 20 * F, 100000, F);
    CHECK(b > 0 && b <= 2000);
}

static void suggest(void)
{
    uint32_t w, h;
    liverun_suggest(456, 256, 1920, 1080, &w, &h);       // a card
    CHECK(w == 480 && h == 270);
    liverun_suggest(1920, 1080, 1920, 1080, &w, &h);     // the whole screen
    CHECK(w == 1920 && h == 1080);
    liverun_suggest(1900, 1070, 1920, 1080, &w, &h);     // nearly: full size, not a size 20 pixels short
    CHECK(w == 1920 && h == 1080);
    liverun_suggest(100, 56, 1920, 1080, &w, &h);        // tiny: the floor
    CHECK(w == LIVERUN_MIN_W && h == 180);
    liverun_suggest(300, 600, 1920, 1080, &w, &h);       // a tall rectangle: tall enough too
    CHECK(h >= 600 && w >= 300 && w % 32 == 0);
    liverun_suggest(456, 256, 1280, 720, &w, &h);        // a 720p screen
    CHECK(w == 480 && h == 270);
    liverun_suggest(456, 256, 0, 0, &w, &h);
    CHECK(w == 0 && h == 0);
    for (uint32_t rw = 1; rw <= 1920; rw += 7) {          // never smaller than shown, never bigger than the screen
        uint32_t rh = rw * 9 / 16 + 1;
        liverun_suggest(rw, rh, 1920, 1080, &w, &h);
        CHECK(w >= rw || w == 1920);
        CHECK(h >= (rh > 1080 ? 1080 : rh) || h == 1080);
        CHECK(w <= 1920 && h <= 1080 && (h & 1) == 0);
    }
}

static void divider(void)
{
    CHECK(liverun_div(1920, 1080, 0, 0, 99999) == 1);                         // never told a size
    CHECK(liverun_div(1920, 1080, 480, 270, 100) == 1);                       // told a moment ago: time to react
    CHECK(liverun_div(1920, 1080, 480, 270, LIVERUN_SHRINK_GRACE_MS) == 2);   // still big: half rate
    CHECK(liverun_div(480, 270, 480, 270, 99999) == 1);                       // it shrank
    CHECK(liverun_div(640, 360, 480, 270, 99999) == 1);                       // near enough (under twice the area)
    CHECK(liverun_div(960, 540, 480, 270, 99999) == 2);
    CHECK(liverun_div(0, 0, 480, 270, 99999) == 1);                           // shows nothing
}

static void gate(void)
{
    struct liverun_gate g;
    memset(&g, 0, sizeof g);
    // A display list built before the game commit has just latched.
    liverun_gate_built(&g);
    liverun_gate_commit(&g,1,1,100);
    liverun_gate_latched(&g);
    liverun_gate_copied(&g,1);
    CHECK(!liverun_gate_open(&g,200));   // keep direct-scanout ownership
    liverun_gate_copied(&g,0);
    CHECK(liverun_gate_open(&g,201));    // texture fence released the source
    liverun_gate_commit(&g,1,2,300);
    liverun_gate_latched(&g);
    liverun_gate_copied(&g,0);
    CHECK(!liverun_gate_open(&g,400));   // still respect the divisor
    liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g,500));
    memset(&g,0,sizeof g);
    CHECK(liverun_gate_open(&g, 0));                     // nothing committed: it runs
    // The dangerous order: the front program built and queued its list
    // BEFORE the game committed. That flip latching must not release the game.
    liverun_gate_built(&g);                              // list with the old frame
    liverun_gate_commit(&g, 1, 1, 1000);                 // the game commits a new frame
    CHECK(!liverun_gate_open(&g, 1100));
    liverun_gate_latched(&g);                            // the old list latches
    CHECK(!liverun_gate_open(&g, 2000));                 // the new frame is not on screen yet
    liverun_gate_built(&g);                              // next list: has the new frame
    CHECK(!liverun_gate_open(&g, 3000));                 // built, not latched
    liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g, 4000));                  // on screen: the old buffer is free
    CHECK(liverun_gate_open(&g, 4000));
    // The plain order
    liverun_gate_commit(&g, 1, 1, 5000);
    CHECK(!liverun_gate_open(&g, 5001));
    liverun_gate_built(&g);
    liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g, 5002));
    // Half rate: two front flips
    liverun_gate_commit(&g, 1, 2, 6000);
    liverun_gate_built(&g); liverun_gate_latched(&g);
    CHECK(!liverun_gate_open(&g, 6001));
    liverun_gate_built(&g); liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g, 6002));
    // Not shown (the shell shows another page): paced by flips only
    liverun_gate_built(&g);
    liverun_gate_commit(&g, 0, 1, 7000);
    liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g, 7001));
    // The front program stopped flipping: released after the limit, not before
    liverun_gate_commit(&g, 1, 1, 10000);
    CHECK(!liverun_gate_open(&g, 10000 + LIVERUN_GATE_MS * 1000ULL - 1));
    CHECK(liverun_gate_open(&g, 10000 + LIVERUN_GATE_MS * 1000ULL));
    // A vsync wait: one front flip, whatever was built
    liverun_gate_wait_flips(&g, 1, 20000);
    CHECK(!liverun_gate_open(&g, 20001));
    liverun_gate_latched(&g);
    CHECK(liverun_gate_open(&g, 20002));
    // Many frames: the game never gets ahead of the screen
    for (int i = 0; i < 1000; i++) {
        liverun_gate_commit(&g, 1, 1, 30000 + i);
        CHECK(!liverun_gate_open(&g, 30000 + i));
        liverun_gate_built(&g);
        CHECK(!liverun_gate_open(&g, 30000 + i));
        liverun_gate_latched(&g);
        CHECK(liverun_gate_open(&g, 30000 + i));
        CHECK(g.latched_seq == g.set_seq);
    }
}

static void gpu(void)
{
    // at the start of the front program's wait: always
    CHECK(liverun_gpu_start_ok(0, 0, 16667));
    CHECK(liverun_gpu_start_ok(LIVERUN_GPU_EARLY_US, 100, 9000));
    // later: only when it fits before the vblank
    CHECK(!liverun_gpu_start_ok(3000, 6000, 8000));
    CHECK(liverun_gpu_start_ok(3000, 8500, 8000));
    CHECK(!liverun_gpu_start_ok(3000, 8499, 8000));
    CHECK(liverun_gpu_start_ok(3000, 2000, 1000));
    // the estimate follows what frames take, and a frame not done in its wait counts as a whole frame
    uint32_t e = LIVERUN_GPU_EST0_US;
    for (int i = 0; i < 40; i++) e = liverun_gpu_est(e, 1000, 1, 16667);
    CHECK(e >= 1000 && e <= 1010);
    for (int i = 0; i < 40; i++) e = liverun_gpu_est(e, 2000, 0, 16667);
    CHECK(e >= 16600 && e <= 16667);
    CHECK(liverun_gpu_est(8000, 900000, 1, 16667) == (8000 * 3 + 16667) / 4);
}

int main(void)
{
    gpu();
    budget();
    suggest();
    divider();
    gate();
    printf("liverun: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
