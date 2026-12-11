// Host test of the browser viewer (src/net/view.c): compositing into the
// stream size, the sliced encode inside its CPU budget, the core-3 path,
// credits, and the input messages. Writes view_test.jpg for check_view.py.
#include "view.h"
#include "view_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- kernel stubs ----
#include <time.h>
static uint64_t clk;                                 // simulated waits, added to the real clock (1 MHz)
uint64_t read_cntpct(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u + clk;
}
uint32_t read_cntfrq(void) { return 1000000; }
void dbg_log(const char *s) { printf("  log: %s\n", s); }
int view_host_core3;
_Thread_local int view_host_foreground=1;
int smp_run_on(uint32_t core, void (*fn)(void)) { (void)core;fn();return 0; }

static uint32_t *main_px, *ovl_px;
int hvs_planes(struct hvs_plane *p, int max)
{
    (void)max;
    p[0] = (struct hvs_plane){ main_px, 1920, 1080, 1920 * 4, 0, 0, 1920, 1080, 0xFFF, -1, 0 };
    p[1] = (struct hvs_plane){ ovl_px, 64, 64, 64 * 4, 100, 200, 64, 64, 0xFFF, 2, 1 };   // a pointer-like ARGB overlay
    return 2;
}
int hvs_overlay_argb(int i) { return i == 2; }

static int n_mouse, last_dx, last_dy, last_btn, n_pad, pad_buttons, n_key, last_usage, last_mods, last_down, n_rel;
static int ptr_x = 500, ptr_y = 500;
int vinput_remote_mouse(int type, int code, int value, int value2)
{
    n_mouse++;
    if (type == VEV_MOUSE_MOVE) { last_dx = value; last_dy = value2; ptr_x += value; ptr_y += value2; }
    if (type == VEV_MOUSE_BUTTON) last_btn = code * 10 + value;
    return 0;
}
int vinput_remote_pad(int kind, uint32_t buttons, uint32_t mask, int axis, int axis_value)
{
    (void)kind; (void)axis_value;
    n_pad++;
    if (axis < 0) pad_buttons = (int)(buttons & mask);
    return 0;
}
int pointer_abi_get(struct pin_pointer_state *o) { memset(o, 0, sizeof *o); o->x = ptr_x; o->y = ptr_y; return 0; }
void remote_view_key(int usage, int mods, int down) { n_key++; last_usage = usage; last_mods = mods; last_down = down; }
void remote_view_release(void) { n_rel++; }

static void msg(const char *s) { view_msg(s, (uint32_t)strlen(s)); }

// Pumps view_work like the network slice: one call per ~2 ms of wall time.
static int get_frame(const uint8_t **p, uint32_t *n, int max_calls, int *calls)
{
    for (int i = 0; i < max_calls; i++) {
        clk += 2000;
        view_foreground();
        view_work();
        if (view_frame(p, n)) { *calls = i + 1; return 1; }
    }
    return 0;
}

int main(void)
{
    main_px = malloc(1920 * 1080 * 4);
    ovl_px = malloc(64 * 64 * 4);
    for (int y = 0; y < 1080; y++)
        for (int x = 0; x < 1920; x++)
            main_px[y * 1920 + x] = (uint32_t)((x * 255 / 1919) << 16 | (y * 255 / 1079) << 8 | (((x / 120 + y / 120) & 1) ? 200 : 40));
    for (int i = 0; i < 64 * 64; i++) ovl_px[i] = (i % 64 < 32) ? 0xFFFFFFFFu : 0x00FF0000u;   // left half opaque white, right transparent

    uint32_t len;
    const char *page = view_page(&len);
    CHECK(len > 1000 && !memcmp(page, "<!DOCTYPE html>", 15), "page embedded (%u bytes)", len);

    CHECK(view_open() == 0, "open");
    CHECK(view_open() == -1, "one viewer at a time");
    uint8_t *cached=0;unsigned cw=0,ch=0;uint32_t age=0;
    CHECK(view_snapshot_copy(&cached,&cw,&ch,&age)<0,"no private cache before capture");
    char hello[64];
    view_hello(hello, sizeof hello);
    CHECK(!strcmp(hello, "ok 1920 1080 960 540"), "hello: %s", hello);

    // sliced encode at 25 % share, 2 ms slices
    const uint8_t *p;
    uint32_t n;
    int calls = 0;
    CHECK(get_frame(&p, &n, 2000, &calls), "a frame came out");
    printf("  sliced: frame of %u bytes after %d slices\n", n, calls);
    CHECK(n > 1000 && p[0] == 0xFF && p[1] == 0xD8, "JPEG");
    FILE *f = fopen("build/test_view/view_test.jpg", "wb");
    if (f) { fwrite(p, 1, n, f); fclose(f); }
    CHECK(view_snapshot_copy(&cached,&cw,&ch,&age)==0 && cw==960 && ch==540,"private cached snapshot after capture");
    free(cached);
    // credits: 2 at the start, 1 used: one more frame, then none until an ack
    view_sent();
    CHECK(get_frame(&p, &n, 2000, &calls), "second frame on the remaining credit");
    view_sent();
    CHECK(!get_frame(&p, &n, 200, &calls), "no frame without an ack");
    msg("a");
    CHECK(get_frame(&p, &n, 2000, &calls), "a frame after the ack");
    view_sent();
    // the budget: share 10 % -> roughly 2.5x as many slices as 25 %
    msg("s 960 60 60 10");
    msg("a");
    int c25 = calls;
    CHECK(get_frame(&p, &n, 5000, &calls), "frame at 10 %%");
    view_sent();
    printf("  slices: %d at 25 %%, %d at 10 %%\n", c25, calls);
    CHECK(calls > c25 * 2, "a smaller share spreads the frame wider (%d vs %d)", calls, c25);
    // core 3: the whole frame in one go
    view_host_core3 = 1;
    msg("a");
    clk += 100000;
    CHECK(get_frame(&p, &n, 1000, &calls), "core 3 path: posted, picked up next call (%d calls)", calls);
    view_sent();
    view_host_core3 = 0;
    // spare time: a 60 Hz front program that is busy `busy` us per frame
    // presents; the viewer gets the rest minus 2 ms, the bucket stays off
    {
        msg("s 640 60 30 25");
        msg("a"); msg("a"); msg("a");
        int got = 0, polls_worked = 0, over = 0;
        uint64_t worst = 0;
        for (int fr = 0; fr < 120; fr++) {
            uint32_t busy = 9000, head = 16667 - busy;
            uint64_t t0 = read_cntpct();
            view_present(head);
            uint64_t spent = read_cntpct() - t0;
            if (spent > worst) worst = spent;
            if (spent > head - 2000 + 1500) over++;           // one row / MCU row of slack
            clk += 16667;
            if (view_work()) polls_worked++;
            const uint8_t *fp; uint32_t fn;
            if (view_frame(&fp, &fn)) { got++; view_sent(); msg("a"); }
        }
        printf("  spare time: %d frames in 120 presents (2 s), longest slice %llu us (budget %u)\n",
               got, (unsigned long long)worst, 16667 - 9000 - 2000);
        CHECK(got >= 30, "spare time alone gives >= 15 fps at 640x360 (%d in 2 s)", got);
        CHECK(over == 0, "never past the vblank margin (%d over)", over);
        CHECK(polls_worked == 0, "the bucket stays off while presents have spare time (%d)", polls_worked);
        // no spare time at all (head 1 ms): the bucket helps out after a second without a frame
        msg("a"); msg("a");
        int got2 = 0;
        for (int fr = 0; fr < 180; fr++) {
            view_present(1000);
            view_foreground();
            clk += 8000;
            view_work();
            clk += 8667;
            const uint8_t *fp; uint32_t fn;
            if (view_frame(&fp, &fn)) { got2++; view_sent(); msg("a"); }
        }
        printf("  no spare time: %d frames in 3 s (starvation floor)\n", got2);
        CHECK(got2 >= 1 && got2 <= 6, "starved: the bucket gives about one frame a second (%d)", got2);
        // presents stop (an idle dashboard): the bucket takes over within 100 ms
        clk += 200000;
        CHECK(get_frame(&p, &n, 2000, &calls), "idle front: the bucket makes frames");
        view_sent();
        msg("a");
    }
    // size change
    msg("s 640 50 30 25");
    view_hello(hello, sizeof hello);
    CHECK(!strcmp(hello, "ok 1920 1080 640 360"), "resize: %s", hello);

    // input
    msg("k 4 1");
    CHECK(n_key == 1 && last_usage == 4 && last_down == 1 && last_mods == 0, "key a down");
    msg("k 225 0");
    CHECK(last_usage == 0 && last_mods == 2 && last_down == 0, "left shift up is a modifier (%d %d)", last_usage, last_mods);
    msg("m 600 450");
    CHECK(last_dx == 100 && last_dy == -50 && ptr_x == 600, "absolute move as a delta (%d %d)", last_dx, last_dy);
    msg("m 600 450");
    CHECK(n_mouse == 1, "no move when already there");
    msg("b 1 1");
    CHECK(last_btn == 11, "right button down (%d)", last_btn);
    msg("p 4097 0 0 0 0 0 0");                     // A (0) + D-pad up (12)
    CHECK(pad_buttons == (1 << PAD_A | 1 << PAD_UP), "pad: A + up (%x)", pad_buttons);
    int np = n_pad;
    msg("p 4097 0 0 0 0 0 0");
    CHECK(n_pad == np, "unchanged pad state sends nothing");
    msg("p 4097 16000 0 0 0 0 0");
    CHECK(n_pad == np + 1, "one axis changed: one event");
    msg("garbage 1 2 3");
    msg("k");
    msg("p 1 2");
    view_close();
    CHECK(n_rel >= 1, "close releases input");
    CHECK(view_open() == 0, "reopen after close");
    view_close();
    printf(fails ? "view_test: %d FAILED\n" : "view_test: all passed\n", fails);
    return fails != 0;
}
