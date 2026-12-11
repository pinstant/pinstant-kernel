// test_watch.c - host test of the app watcher's rules (src/kernel/watch.c).
// GPL-2.0-or-later (this project). Agent A.
#include <stdio.h>
#include <string.h>
#include "watch.h"

static int fails, runs;
#define CHECK(expr, want) do { long long got_ = (long long)(expr); runs++; \
    if (got_ != (long long)(want)) { fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #expr, got_, (long long)(want)); } } while (0)

static struct watch_cfg C;
static struct watch_st st(int kind, uint64_t silent_ms)
{
    struct watch_st s;
    memset(&s, 0, sizeof s);
    s.kind = kind;
    s.started = 1;                                   // past its first frame (start-up: see below)
    s.beat_ms = 100000;
    s.now_ms = s.beat_ms + silent_ms;
    return s;
}

int main(void)
{
    watch_cfg_default(&C);
    struct watch_st s;

    // defaults as specified: 5 s games/apps, much shorter microapps, 10 s Wait, 30 s loading cap
    CHECK(C.limit_ms[WATCH_GAME], 5000);
    CHECK(C.limit_ms[WATCH_MODAL], 5000);
    CHECK(C.limit_ms[WATCH_MICRO] < C.limit_ms[WATCH_GAME], 1);
    CHECK(C.wait_ms, 10000);
    CHECK(C.loading_cap_ms, 30000);
    CHECK(C.limit_ms[WATCH_GAME] + C.kernel_extra_ms < 15000, 1);   // before the hardware watchdog

    // a game: fine up to the limit, then the player is asked
    s = st(WATCH_GAME, 4999); CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_GAME, 5000); CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_GAME, 5001); CHECK(watch_verdict(&C, &s), WV_ASK);
    s = st(WATCH_MODAL, 6000); CHECK(watch_verdict(&C, &s), WV_ASK);
    // microapps and screensavers: closed without asking, sooner
    s = st(WATCH_MICRO, 1400); CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_MICRO, 1600); CHECK(watch_verdict(&C, &s), WV_CLOSE);
    // screensavers: the same 5 s as apps, closed without asking (Pipes was
    // closed at 2 s during its start-up on the Pi)
    CHECK(C.limit_ms[WATCH_SAVER], 5000);
    s = st(WATCH_SAVER, 2100); CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_SAVER, 5100); CHECK(watch_verdict(&C, &s), WV_CLOSE);
    // start-up grace: up to 10 s before the first heartbeat, for every kind
    CHECK(C.start_grace_ms, 10000);
    for (int k = 0; k < WATCH_KINDS; k++) {
        s = st(k, 9000); s.started = 0;
        CHECK(watch_verdict(&C, &s), WV_OK);
    }
    s = st(WATCH_SAVER, 10100); s.started = 0; CHECK(watch_verdict(&C, &s), WV_CLOSE);
    s = st(WATCH_GAME, 10100); s.started = 0; CHECK(watch_verdict(&C, &s), WV_ASK);
    s = st(WATCH_MICRO, 9000); s.started = 0; CHECK(watch_verdict(&C, &s), WV_OK);   // 1.5 s only once running
    s = st(WATCH_MICRO, 1600); CHECK(watch_verdict(&C, &s), WV_CLOSE);
    s = st(WATCH_GAME, 14000); s.started = 0; s.in_kernel = 1;                      // start-up inside a kernel call
    CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_SHELL, 10500); s.started = 0; CHECK(watch_verdict(&C, &s), WV_CLOSE); // the larger of the two (both 10 s)
    s = st(WATCH_SHELL, 10500); CHECK(watch_verdict(&C, &s), WV_CLOSE);
    // the dashboard: a longer limit, relaunched without asking
    CHECK(C.limit_ms[WATCH_SHELL], 10000);
    s = st(WATCH_SHELL, 9000); CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_SHELL, 10001); CHECK(watch_verdict(&C, &s), WV_CLOSE);
    // stuck inside a kernel call: a little longer (slow drivers)
    s = st(WATCH_GAME, 8000); s.in_kernel = 1; CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_GAME, 10001); s.in_kernel = 1; CHECK(watch_verdict(&C, &s), WV_ASK);

    // loading hint: capped at 30 s, 0 ends it
    CHECK(watch_loading_until(&C, 1000, 0), 0);
    CHECK(watch_loading_until(&C, 1000, 12000), 13000);
    CHECK(watch_loading_until(&C, 1000, 600000), 31000);
    s = st(WATCH_GAME, 20000); s.loading_until_ms = s.now_ms + 1; CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_GAME, 20000); s.loading_until_ms = s.now_ms; CHECK(watch_verdict(&C, &s), WV_ASK);

    // Wait: fine for 10 s more, then asked again
    s = st(WATCH_GAME, 9000); s.wait_until_ms = s.now_ms + 1000; CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_GAME, 16000); s.wait_until_ms = s.now_ms - 1; CHECK(watch_verdict(&C, &s), WV_ASK);

    // ignored QUIT_REQUEST past its grace: force-closed, even while it still beats
    s = st(WATCH_GAME, 10); s.quit_deadline_ms = s.now_ms - 1; CHECK(watch_verdict(&C, &s), WV_CLOSE);
    s = st(WATCH_GAME, 10); s.quit_deadline_ms = s.now_ms + 100; CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(WATCH_MODAL, 10); s.quit_deadline_ms = s.now_ms - 1; CHECK(watch_verdict(&C, &s), WV_CLOSE);

    // odd clocks / input
    s = st(WATCH_GAME, 0); s.now_ms = s.beat_ms - 5; CHECK(watch_verdict(&C, &s), WV_OK);
    s = st(99, 60000); CHECK(watch_verdict(&C, &s), WV_OK);
    CHECK(watch_verdict(0, &s), WV_OK);

    // the dialog's corners: transparent outside, opaque inside, colour kept
    {
        static uint32_t px[60 * 40];
        for (int i = 0; i < 60 * 40; i++) px[i] = 0x123456;
        watch_round_corners(px, 60, 40, 60, 10);
        CHECK(px[0] >> 24, 0);                          // top-left corner
        CHECK(px[59] >> 24, 0);
        CHECK(px[39 * 60] >> 24, 0);
        CHECK(px[39 * 60 + 59] >> 24, 0);
        CHECK(px[20 * 60 + 30] >> 24, 255);             // middle
        CHECK(px[0 * 60 + 30] >> 24, 255);              // top edge, between the corners
        CHECK(px[20 * 60 + 0] >> 24, 255);              // left edge
        CHECK(px[0] & 0xFFFFFF, 0x123456);
        unsigned mid = px[3 * 60 + 3] >> 24;            // on the arc: partly covered
        CHECK(mid > 0 && mid < 255, 1);
    }
    printf("watch: %d checks, %d failed\n", runs, fails);
    return fails != 0;
}
