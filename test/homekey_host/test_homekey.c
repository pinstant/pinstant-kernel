// test_homekey.c - host tests for src/kernel/homekey.c: short press vs hold
// on the keyboard Home key and the pad Guide button. GPL-2.0-or-later. Agent G.
//   cc -Wall -Wextra -Werror -DHOMEKEY_HOST -Isrc/kernel -o /tmp/hk test/homekey_host/test_homekey.c src/kernel/homekey.c && /tmp/hk
#include <stdio.h>
#include "homekey.h"

static int shorts, holds, fails;
void loader_overlay_toggle(void) { shorts++; }
void loader_home_hold(void) { holds++; }

static uint32_t now;
static void frames(int n, int pad_down) { for (int i = 0; i < n; i++) { now += 16; homekey_tick(now, pad_down, 0); } }
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }
static void reset(void) { shorts = holds = 0; }

int main(void)
{
    // keyboard: a normal tap (down for ~100 ms)
    reset();
    homekey_key(HOMEKEY_KBD, 1); frames(6, 0);
    check(!shorts && !holds, "kbd: nothing while held briefly");
    homekey_key(HOMEKEY_KBD, 0); frames(1, 0);
    check(shorts == 1 && !holds, "kbd tap = one short press, on release");

    // keyboard: hold
    reset();
    homekey_key(HOMEKEY_KBD, 1); frames(37, 0);           // t0 at the first frame: 576 ms held
    check(!holds, "kbd: no hold before 600 ms");
    frames(2, 0);                                         // 608 ms
    check(holds == 1 && !shorts, "kbd: hold fires at 600 ms while still down");
    frames(100, 0);
    check(holds == 1, "kbd: a long hold fires once");
    homekey_key(HOMEKEY_KBD, 0); frames(1, 0);
    check(holds == 1 && !shorts, "kbd: release after a hold does nothing");

    // keyboard: repeated reports of a held key (new program reading the same report)
    reset();
    homekey_key(HOMEKEY_KBD, 1); frames(40, 0);
    homekey_key(HOMEKEY_KBD, 1); homekey_key(HOMEKEY_KBD, 1); frames(5, 0);
    homekey_key(HOMEKEY_KBD, 0); frames(1, 0);
    check(holds == 1 && !shorts, "kbd: the same held key reported again is not a new press");

    // keyboard: press and release inside one frame
    reset();
    homekey_key(HOMEKEY_KBD, 1); homekey_key(HOMEKEY_KBD, 0); frames(1, 0);
    check(shorts == 1 && !holds, "kbd: a tap shorter than a frame still counts");

    // keyboard: release seen with no press (a resumed program's stale report)
    reset();
    homekey_key(HOMEKEY_KBD, 0); frames(3, 0);
    check(!shorts && !holds, "kbd: a stray release does nothing");

    // pad Guide: tap, hold, sub-frame tap
    reset();
    frames(5, 1); frames(1, 0);
    check(shorts == 1 && !holds, "pad tap = short press");
    reset();
    frames(40, 1); frames(1, 0);
    check(holds == 1 && !shorts, "pad hold = dashboard, release silent");
    reset();
    now += 16; homekey_tick(now, 0, 1);
    check(shorts == 1, "pad: a tap inside one frame (press count, level 0)");
    reset();
    now += 16; homekey_tick(now, 1, 1); frames(3, 1); frames(1, 0);
    check(shorts == 1, "pad: press counted and seen down is one press, not two");

    // both sources: kbd down, pad down too, kbd up, pad up = one press
    reset();
    homekey_key(HOMEKEY_KBD, 1); frames(2, 0);
    frames(2, 1);
    homekey_key(HOMEKEY_KBD, 0); frames(2, 1);
    frames(1, 0);
    check(shorts == 1 && !holds, "kbd + pad overlapping = one short press");

    // two quick taps = two short presses
    reset();
    homekey_key(HOMEKEY_KBD, 1); frames(3, 0); homekey_key(HOMEKEY_KBD, 0); frames(3, 0);
    homekey_key(HOMEKEY_KBD, 1); frames(3, 0); homekey_key(HOMEKEY_KBD, 0); frames(3, 0);
    check(shorts == 2, "two taps = two short presses");

    // clock wrap
    reset();
    now = 0xFFFFFF00u;
    homekey_key(HOMEKEY_KBD, 1); frames(40, 0);
    homekey_key(HOMEKEY_KBD, 0); frames(1, 0);
    check(holds == 1 && !shorts, "hold across the 32-bit ms wrap");

    // the house key (consumer AC Home): counted where the report is read,
    // taken by the foreground each frame and run like a pad's Guide
    {
        int down = 0;
        reset();
        homekey_usage(0x0C, 0x223, 1);
        int n = homekey_usage_take(&down); now += 16; homekey_tick(now, down, n);
        check(n == 1 && down && !shorts && !holds, "house key: nothing while held briefly");
        homekey_usage(0x0C, 0x223, 0);
        n = homekey_usage_take(&down); now += 16; homekey_tick(now, down, n);
        check(n == 0 && !down && shorts == 1 && !holds, "house key tap = one short press, on release");
        reset();
        homekey_usage(0x0C, 0x223, 1); homekey_usage(0x0C, 0x223, 0);       // down and up between two frames
        n = homekey_usage_take(&down); now += 16; homekey_tick(now, down, n);
        check(n == 1 && !down && shorts == 1, "house key: a tap shorter than a frame still counts");
        reset();
        homekey_usage(0x0C, 0x223, 1);
        for (int i = 0; i < 40; i++) { n = homekey_usage_take(&down); now += 16; homekey_tick(now, down, n); }
        check(holds == 1 && !shorts, "house key held: the dashboard, once");
        homekey_usage(0x0C, 0x223, 0);
        n = homekey_usage_take(&down); now += 16; homekey_tick(now, down, n);
        check(holds == 1 && !shorts, "house key: release after a hold does nothing");
        reset();
        homekey_usage(0x0C, 0xE9, 1); homekey_usage(0x07, 0x223, 1);        // volume up; the wrong page
        n = homekey_usage_take(&down);
        check(n == 0 && !down, "other usages are not Home");
        homekey_usage(0x0C, 0x223, 0); homekey_usage(0x0C, 0x223, 0);       // releases with no press (a device unplugged twice over)
        homekey_usage(0x0C, 0x223, 1);
        n = homekey_usage_take(&down);
        check(n == 1 && down, "stray releases do not leave the count below zero");
        homekey_usage(0x0C, 0x223, 0); homekey_usage_take(&down);
    }

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
