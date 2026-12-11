// test_trypolicy.c - host test of src/kernel/trypolicy.h: every order of
// confirm, health timer, reboot and replacement ends the way it should.
#include <stdio.h>
#include <stdlib.h>
#include "../../src/kernel/trypolicy.h"

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL: %s (line %d)\n", what, __LINE__); fails++; } } while (0)

#define HEALTHY 30000
#define CONFIRM 300000

// Simulated boot: events at given ms; returns what happened.
enum { R_STAYS, R_PROMOTED, R_REVERTED };
struct ev { uint64_t at; int kind; };   // kind: 1 confirm, 2 reboot, 3 replaced
static int run(int tryboot, int need_confirm, const struct ev *evs, int nev, int *confirm_answer, uint64_t promo_ms)
{
    struct trystate s = { .tryboot = tryboot, .need_confirm = need_confirm };
    uint64_t promo_done = 0;
    int e = 0;
    for (uint64_t t = 0; t <= 400000; t += 16) {
        while (e < nev && evs[e].at <= t) {
            switch (evs[e].kind) {
            case 1: { int r = try_confirm(&s); if (confirm_answer) *confirm_answer = r; break; }
            case 2: {
                int r = try_on_reboot(&s);
                if (r) return R_PROMOTED;                 // finished synchronously before the reboot
                if (promo_done && t >= promo_done) return R_PROMOTED;
                return R_STAYS;
            }
            case 3: s.cancelled = 1; promo_done = 0; break;
            }
            e++;
        }
        if (s.started && promo_done && t >= promo_done && !s.cancelled) return R_PROMOTED;
        int a = try_frame(&s, t >= HEALTHY, t, CONFIRM);
        if (a == TRY_START) promo_done = t + promo_ms;
        if (a == TRY_REVERT) return R_REVERTED;
    }
    return R_STAYS;
}

int main(void)
{
    int ans;
    // confirm before the health timer: promoted, answer "confirmed"
    { struct ev v[] = { { 10000, 1 } }; ans = -1;
      CHECK(run(1, 1, v, 1, &ans, 5000) == R_PROMOTED, "confirm before health -> promoted"); CHECK(ans == 1, "confirm before health answers 1"); }
    // confirm after the health timer (promotion waits for it)
    { struct ev v[] = { { 60000, 1 } }; ans = -1;
      CHECK(run(1, 1, v, 1, &ans, 5000) == R_PROMOTED, "confirm after health -> promoted"); CHECK(ans == 1, "late confirm answers 1"); }
    // the hardware case: a tryboot that promotes on its own (no confirm
    // marker), the PC's confirm arrives mid-promotion, then it reboots
    { struct ev v[] = { { 31000, 1 }, { 32000, 2 } }; ans = -1;
      CHECK(run(1, 0, v, 2, &ans, 20000) == R_PROMOTED, "reboot mid-promotion -> finished, promoted"); CHECK(ans == 2, "confirm mid-promotion answers 2 (not 'nothing')"); }
    // confirmed, rebooted before the health timer
    { struct ev v[] = { { 5000, 1 }, { 8000, 2 } };
      CHECK(run(1, 1, v, 2, 0, 5000) == R_PROMOTED, "confirmed then early reboot -> promoted"); }
    // never confirmed: back to os/current after CONFIRM_MS
    CHECK(run(1, 1, 0, 0, 0, 5000) == R_REVERTED, "no confirm -> reverted");
    // never confirmed, rebooted early: not promoted
    { struct ev v[] = { { 40000, 2 } };
      CHECK(run(1, 1, v, 1, 0, 5000) == R_STAYS, "unconfirmed reboot -> not promoted"); }
    // local tryboot (no PC): promoted once healthy, without a confirm
    CHECK(run(1, 0, 0, 0, 0, 5000) == R_PROMOTED, "local tryboot -> promoted when healthy");
    // local tryboot rebooted before healthy: not promoted
    { struct ev v[] = { { 10000, 2 } };
      CHECK(run(1, 0, v, 1, 0, 5000) == R_STAYS, "local tryboot early reboot -> not promoted"); }
    // os replaced (direct deploy over a tryboot): never promoted, confirm says nothing
    { struct ev v[] = { { 5000, 3 }, { 6000, 1 }, { 50000, 2 } }; ans = -1;
      CHECK(run(1, 1, v, 3, &ans, 5000) == R_STAYS, "replaced -> not promoted"); CHECK(ans == 0, "confirm after replace answers 0"); }
    // a normal boot: confirm answers 0, nothing happens
    { struct ev v[] = { { 1000, 1 } }; ans = -1;
      CHECK(run(0, 0, v, 1, &ans, 5000) == R_STAYS, "normal boot stays"); CHECK(ans == 0, "normal boot confirm answers 0"); }
    // double confirm
    { struct trystate s = { .tryboot = 1, .need_confirm = 1 };
      CHECK(try_confirm(&s) == 1 && try_confirm(&s) == 2, "second confirm answers 2"); }
    printf(fails ? "trypolicy: %d FAILED\n" : "trypolicy: all passed\n", fails);
    return fails != 0;
}
