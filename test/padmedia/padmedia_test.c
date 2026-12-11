// padmedia_test.c - host test of the pad media shortcut (src/kernel/padmedia.c).
// bash test/padmedia/run.sh. Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <string.h>
#include "padmedia.h"
#include "pin_abi.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct pm_event got[64];
static int ngot;
static uint32_t cmds[64];
static int steps[64], ncmd;
static void emit(void *c, const struct pm_event *e) { (void)c; if (ngot < 64) got[ngot++] = *e; }
static void command(void *c, uint32_t cmd, int step) { (void)c; if (ncmd < 64) { cmds[ncmd] = cmd; steps[ncmd++] = step; } }
static const struct padmedia_io io = { emit, command, 0 };

static void clear(void) { ngot = ncmd = 0; padmedia_reset(); }
static void btn(int code, int down, uint32_t t, int active)
{
    struct pm_event e = { PM_BUTTON, 0, (uint16_t)code, down };
    padmedia_input(&io, &e, t, active);
}
static void axis(int code, int v, uint32_t t, int active)
{
    struct pm_event e = { PM_AXIS, 0, (uint16_t)code, v };
    padmedia_input(&io, &e, t, active);
}
static int is(int i, int type, int code, int v) { return i < ngot && got[i].type == type && got[i].code == code && got[i].value == v; }

int main(void)
{
    // no session: everything passes at once, untouched
    clear();
    btn(PIN_PAD_START, 1, 0, 0); btn(PIN_PAD_BACK, 1, 5, 0); btn(PIN_PAD_RB, 1, 10, 0);
    btn(PIN_PAD_RB, 0, 20, 0); btn(PIN_PAD_BACK, 0, 30, 0); btn(PIN_PAD_START, 0, 40, 0);
    CHECK(ngot == 6 && ncmd == 0 && is(0, PM_BUTTON, PIN_PAD_START, 1) && is(2, PM_BUTTON, PIN_PAD_RB, 1));

    // a lone Start: held back for the window, then delivered; its release follows
    clear();
    btn(PIN_PAD_START, 1, 0, 1);
    padmedia_tick(&io, 50, 1);
    CHECK(ngot == 0);
    padmedia_tick(&io, PADMEDIA_WINDOW_MS, 1);
    CHECK(ngot == 1 && is(0, PM_BUTTON, PIN_PAD_START, 1));
    btn(PIN_PAD_START, 0, 500, 1);
    CHECK(ngot == 2 && is(1, PM_BUTTON, PIN_PAD_START, 0));

    // a quick tap of Select: down + up together at the release
    clear();
    btn(PIN_PAD_BACK, 1, 0, 1);
    btn(PIN_PAD_BACK, 0, 40, 1);
    CHECK(ngot == 2 && is(0, PM_BUTTON, PIN_PAD_BACK, 1) && is(1, PM_BUTTON, PIN_PAD_BACK, 0));

    // Start, then another button inside the window: Start first, order kept
    clear();
    btn(PIN_PAD_START, 1, 0, 1);
    btn(PIN_PAD_A, 1, 30, 1);
    CHECK(ngot == 2 && is(0, PM_BUTTON, PIN_PAD_START, 1) && is(1, PM_BUTTON, PIN_PAD_A, 1) && ncmd == 0);

    // the combo: the game sees none of it
    clear();
    btn(PIN_PAD_START, 1, 0, 1);
    btn(PIN_PAD_BACK, 1, 60, 1);
    btn(PIN_PAD_RB, 1, 100, 1); btn(PIN_PAD_RB, 0, 150, 1);
    btn(PIN_PAD_LB, 1, 200, 1); btn(PIN_PAD_LB, 0, 250, 1);
    btn(PIN_PAD_A, 1, 300, 1); btn(PIN_PAD_A, 0, 350, 1);
    padmedia_tick(&io, 1000, 1);
    btn(PIN_PAD_BACK, 0, 1100, 1); btn(PIN_PAD_START, 0, 1150, 1);
    CHECK(ngot == 0);
    CHECK(ncmd == 3 && cmds[0] == PIN_MEDIA_CMD_NEXT && cmds[1] == PIN_MEDIA_CMD_PREV && cmds[2] == PIN_MEDIA_CMD_TOGGLE);
    // other buttons during the combo still reach the game
    clear();
    btn(PIN_PAD_BACK, 1, 0, 1); btn(PIN_PAD_START, 1, 10, 1);
    btn(PIN_PAD_X, 1, 20, 1);
    CHECK(ngot == 1 && is(0, PM_BUTTON, PIN_PAD_X, 1));

    // volume: LT once, RT held repeats; trigger axes are hidden during the combo, then catch up
    clear();
    btn(PIN_PAD_START, 1, 0, 1); btn(PIN_PAD_BACK, 1, 10, 1);
    axis(PIN_PAD_AXIS_LT, 30000, 20, 1);
    btn(PIN_PAD_LT, 1, 20, 1); btn(PIN_PAD_LT, 0, 60, 1);
    axis(PIN_PAD_AXIS_LT, 0, 60, 1);
    btn(PIN_PAD_RT, 1, 100, 1);
    axis(PIN_PAD_AXIS_RT, 32767, 100, 1);
    for (uint32_t t = 110; t < 900; t += 16) padmedia_tick(&io, t, 1);
    btn(PIN_PAD_RT, 0, 900, 1);
    padmedia_tick(&io, 1500, 1);
    CHECK(ncmd == 1 + 1 + 3);
    CHECK(cmds[0] == PIN_MEDIA_CMD_VOLUME && steps[0] == -1 && steps[1] == 1 && steps[4] == 1);
    CHECK(ngot == 0);
    btn(PIN_PAD_START, 0, 1600, 1);                     // combo over: RT's axis catches up
    CHECK(ngot == 2 && is(0, PM_AXIS, PIN_PAD_AXIS_LT, 0) && is(1, PM_AXIS, PIN_PAD_AXIS_RT, 32767));
    btn(PIN_PAD_BACK, 0, 1650, 1);
    CHECK(ngot == 2);
    // and the next lone Start works normally
    btn(PIN_PAD_START, 1, 2000, 1);
    padmedia_tick(&io, 2000 + PADMEDIA_WINDOW_MS, 1);
    CHECK(ngot == 3 && is(2, PM_BUTTON, PIN_PAD_START, 1));

    // Start held long (the game has it), then Select: still a combo, the game gets Start's release
    clear();
    btn(PIN_PAD_START, 1, 0, 1);
    padmedia_tick(&io, 500, 1);
    btn(PIN_PAD_BACK, 1, 600, 1);
    btn(PIN_PAD_RB, 1, 650, 1);
    CHECK(ncmd == 1 && cmds[0] == PIN_MEDIA_CMD_NEXT);
    CHECK(ngot == 1 && is(0, PM_BUTTON, PIN_PAD_START, 1));
    btn(PIN_PAD_BACK, 0, 700, 1); btn(PIN_PAD_START, 0, 710, 1); btn(PIN_PAD_RB, 0, 720, 1);
    CHECK(ngot == 1);                                   // swallowed: the combo's releases
    // the session ends while Start is held back: it goes to the game at the next tick
    clear();
    btn(PIN_PAD_START, 1, 0, 1);
    padmedia_tick(&io, 10, 0);
    CHECK(ngot == 1 && is(0, PM_BUTTON, PIN_PAD_START, 1));
    printf(fails ? "padmedia_test: %d FAILED\n" : "padmedia_test: all passed\n", fails);
    return fails != 0;
}
