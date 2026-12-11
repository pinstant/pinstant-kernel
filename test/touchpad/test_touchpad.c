// test_touchpad.c - host tests for the DS4 touchpad mouse (src/kernel/touchpad.c).
// Reports are built in the documented DS4 0x01 layout (USB, and Bluetooth
// 0x11 after bt_pads.c). Build: cc -DHOST -Isrc/kernel test/touchpad/test_touchpad.c
// src/kernel/touchpad.c src/kernel/bt/bt_pads.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "touchpad.h"
#include "bt/bt_pads.h"

static int fails, checks;
#define check(c, m) do { checks++; if (!(c)) { fails++; printf("FAIL %s (line %d)\n", m, __LINE__); } } while (0)

static uint16_t ts;
// A 64-byte USB report: fingers given as (x, y), or x < 0 = not touching.
static void rep(uint8_t *d, int click, int x0, int y0, int id0, int x1, int y1, int id1)
{
    memset(d, 0, 64);
    d[0] = 0x01; d[1] = d[2] = d[3] = d[4] = 0x80; d[5] = 0x08;
    d[7] = click ? 0x02 : 0;
    ts += 750;                                    // 4 ms in 5.33 us units (250 Hz)
    d[10] = (uint8_t)ts; d[11] = (uint8_t)(ts >> 8);
    d[33] = 1;
    int xs[2] = { x0, x1 }, ys[2] = { y0, y1 }, ids[2] = { id0, id1 };
    for (int i = 0; i < 2; i++) {
        uint8_t *f = d + 35 + 4 * i;
        if (xs[i] < 0) { f[0] = 0x80; continue; }
        f[0] = (uint8_t)(ids[i] & 0x7F);
        f[1] = (uint8_t)xs[i];
        f[2] = (uint8_t)(((xs[i] >> 8) & 0x0F) | ((ys[i] & 0x0F) << 4));
        f[3] = (uint8_t)(ys[i] >> 4);
    }
}

int main(void)
{
    struct tpad t; struct tp_ev e; uint8_t d[64]; uint32_t ms = 1000;

    // one finger: first contact never moves the pointer, then slow moves are 1:1
    tpad_init(&t);
    rep(d, 0, 500, 400, 1, -1, 0, 0);
    check(!tpad_ds4(&t, d, 64, ms, &e) && e.dx == 0, "first contact: no jump");
    rep(d, 0, 501, 400, 1, -1, 0, 0); ms += 4;
    check(!tpad_ds4(&t, d, 64, ms, &e), "1-unit jitter ignored");
    rep(d, 0, 502, 401, 1, -1, 0, 0); ms += 4;
    tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx == 2 && e.dy == 1, "slow drag 1:1 (jitter accumulates, not lost)");
    int sx = 0;
    for (int i = 0; i < 10; i++) { rep(d, 0, 503 + i, 401, 1, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e); sx += e.dx; }
    check(sx >= 0 && sx <= 10, "1 unit per report: sub-jitter steps never overshoot");

    // fast swipe: accelerated, about 3x
    tpad_init(&t);
    rep(d, 0, 100, 400, 2, -1, 0, 0); tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, 140, 400, 2, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx >= 100 && e.dx <= 130, "fast swipe accelerated (40 units in 4 ms -> ~120 px)");

    // lift and touch elsewhere: no jump
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, 1500, 800, 3, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx == 0 && e.dy == 0, "new touch elsewhere: no jump");

    // pad click with one finger = left down, up on release; drag while held
    tpad_init(&t);
    rep(d, 0, 900, 400, 4, -1, 0, 0); tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 1, 900, 400, 4, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 1 && e.up == 0, "click = left down");
    rep(d, 1, 910, 400, 4, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx > 0 && e.down == 0 && e.up == 0, "click-drag moves");
    rep(d, 0, 910, 400, 4, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.up == 1, "click release = left up");
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 0 && e.up == 0, "a clicked touch is no tap");

    // two fingers + click = right button
    tpad_init(&t);
    rep(d, 0, 700, 400, 5, 1100, 420, 6); tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 1, 700, 400, 5, 1100, 420, 6); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 2, "two-finger click = right down");
    rep(d, 1, 700, 400, -1, -1, 0, 0);            // a finger lifts while still pressed
    rep(d, 1, 700, 400, 5, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.up == 0 && e.down == 0, "held right stays right with one finger");
    rep(d, 0, 700, 400, 5, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.up == 2, "release = right up (as pressed)");

    // two-finger tap = right click (down + up together); one-finger tap off by default
    tpad_init(&t);
    rep(d, 0, 700, 400, 7, 1100, 420, 8); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, 701, 401, 7, 1101, 421, 8); ms += 40; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 40; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 2 && e.up == 2, "two-finger tap = right click");
    rep(d, 0, 900, 500, 9, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 60; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 0 && e.up == 0, "one-finger tap: nothing by default");
    t.cfg.tap_click = 1;
    rep(d, 0, 900, 500, 10, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 60; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 1 && e.up == 1, "one-finger tap = left click when enabled");
    rep(d, 0, 900, 500, 11, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 400; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 0, "a long touch is no tap");

    // two-finger vertical drag = wheel (natural: fingers down = +), no pointer move
    tpad_init(&t);
    int wheel = 0, moved = 0;
    for (int i = 0; i <= 20; i++) {
        rep(d, 0, 700, 300 + i * 10, 12, 1100, 320 + i * 10, 13); ms += 8; tpad_ds4(&t, d, 64, ms, &e);
        wheel += e.wheel; moved |= e.dx | e.dy;
    }
    check(wheel == 4 && !moved, "two-finger drag of 200 units = 4 wheel clicks, no movement");
    rep(d, 0, -1, 0, 0, -1, 0, 0); ms += 8; tpad_ds4(&t, d, 64, ms, &e);
    check(e.down == 0, "a scroll is no tap");
    t.cfg.natural_scroll = 0; wheel = 0;
    for (int i = 0; i <= 10; i++) {
        rep(d, 0, 700, 300 + i * 10, 14, 1100, 320 + i * 10, 15); ms += 8; tpad_ds4(&t, d, 64, ms, &e);
        wheel += e.wheel;
    }
    check(wheel == -2, "classic scroll direction");
    // second finger lifts after scrolling: the remaining one does not jump
    rep(d, 0, 700, 400, 14, -1, 0, 0); ms += 8; tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx == 0 && e.dy == 0, "2 -> 1 finger: no jump");

    // release while held (pad gone / app takes the touchpad)
    tpad_init(&t);
    rep(d, 1, 900, 400, 16, -1, 0, 0); tpad_ds4(&t, d, 64, ms, &e);
    check(tpad_release(&t, &e) && e.up == 1, "release lifts the held button");
    check(!tpad_release(&t, &e), "nothing held: nothing to release");

    // the basic Bluetooth report (no touch data) is ignored
    uint8_t basic[10] = { 0x01, 0x80, 0x80, 0x80, 0x80, 0x08, 0, 0x02, 0, 0 };
    tpad_init(&t);
    check(!tpad_ds4(&t, basic, 10, ms, &e), "short report: ignored");

    // Bluetooth 0x11 -> USB layout (bt_pads.c) keeps the touch bytes at the same offsets
    uint8_t usb[64], bt[80], out[96];
    rep(usb, 0, 1234, 567, 17, -1, 0, 0);
    memset(bt, 0, sizeof bt);
    bt[0] = HIDP_DATA_IN; bt[1] = 0x11; bt[2] = 0xC0; bt[3] = 0x00;
    memcpy(bt + 4, usb + 1, 63);
    size_t k = btpad_input(BTPAD_DS4, bt, 78, out, sizeof out);
    check(k >= 43 && !memcmp(out, usb, 43), "BT 0x11 report = the USB layout (touch included)");
    tpad_init(&t);
    tpad_ds4(&t, out, (unsigned)k, ms, &e);
    check(t.f[0].on && t.f[0].x == 1234 && t.f[0].y == 567 && t.f[0].id == 17, "touch decoded from a BT report");

    // Both finger slots are valid: finger0 inactive, finger1 moves.
    tpad_init(&t);rep(d,0,-1,0,0,400,300,21);tpad_ds4(&t,d,64,ms,&e);
    rep(d,0,-1,0,0,410,305,21);ms+=4;tpad_ds4(&t,d,64,ms,&e);
    check(e.dx>0&&e.dy>0&&t.f[1].on,"single second finger moves");
    // Official reports contain several chronological 9-byte touch records.
    uint8_t history[76];memset(history,0,sizeof history);history[0]=1;history[33]=4;
    for(int record=0;record<4;record++){
        rep(d,0,record?100+(record-1)*10:-1,400,22,-1,0,0);
        d[34]=(uint8_t)record;memcpy(history+34+record*9,d+34,9);
    }
    history[10]=d[10];history[11]=d[11];tpad_init(&t);tpad_ds4(&t,history,sizeof history,ms,&e);
    check(e.dx>0&&t.f[0].on&&t.f[0].x==120,"all4 BT history records processed, oldest inactive does not discard later motion");
    // Same history through the actual BT adapter, not guessed clone offsets.
    memset(bt,0,sizeof bt);bt[0]=HIDP_DATA_IN;bt[1]=0x11;memcpy(bt+4,history+1,75);
    k=btpad_input(BTPAD_DS4,bt,79,out,sizeof out);tpad_init(&t);tpad_ds4(&t,out,(unsigned)k,ms,&e);
    check(k==76&&e.dx>0&&t.f[0].x==120,"full BT history survives normalization");
    history[33]=3;tpad_init(&t);tpad_ds4(&t,history,64,ms,&e);
    check(t.f[0].on&&t.f[0].x==110&&e.dx>0,"USB capacity3 processes all samples");
    history[33]=0;tpad_ds4(&t,history,64,ms,&e);
    check(t.f[0].on&&t.touching&&!e.dx&&!e.dy,"zero samples is not a fabricated lift");
    history[33]=5;check(!tpad_ds4(&t,history,sizeof history,ms,&e),"overdeclared/truncated history rejected");
    // Click-only/inactive data must never fabricate a pointer delta.
    memset(history,0,sizeof history);history[0]=1;history[7]=2;history[33]=1;history[35]=0x80;history[39]=0x81;
    memset(history+36,0xff,3);memset(history+40,0x55,3);tpad_init(&t);tpad_ds4(&t,history,sizeof history,ms,&e);
    check(e.down==1&&!e.dx&&!e.dy,"inactive finger coordinates ignored while physical click still works");

    // speed setting
    tpad_init(&t); t.cfg.speed_pct = 200;
    rep(d, 0, 100, 400, 18, -1, 0, 0); tpad_ds4(&t, d, 64, ms, &e);
    rep(d, 0, 102, 400, 18, -1, 0, 0); ms += 4; tpad_ds4(&t, d, 64, ms, &e);
    check(e.dx == 4, "speed 200% (2 units at the base gain = 4 px)");

    printf("touchpad: %d/%d checks passed\n", checks - fails, checks);
    return fails != 0;
}
