// touchpad.h - the DualShock 4 touchpad as a mouse (USB and Bluetooth).
// One finger moves the pointer (with acceleration), a pad click is the left
// button (right with two fingers down), a two-finger tap is a right click,
// a two-finger vertical drag is the wheel. One-finger tap-to-click is
// optional (off by default). A program opts out with the manifest key
// "touchpad": "app" (default "mouse"). GPL-2.0-or-later. Agent G.
#ifndef TOUCHPAD_H
#define TOUCHPAD_H

#include <stdint.h>

// The pure part (host-tested: test/touchpad/test_touchpad.c).
struct tp_cfg {
    int tap_click;            // one-finger tap = left click (default 0)
    int natural_scroll;       // content follows the fingers (default 1)
    int speed_pct;            // pointer speed, percent (default 100)
};
struct tp_finger { int on, id, x, y; };
struct tpad {
    struct tp_cfg cfg;
    struct tp_finger f[2];            // last report
    int ref_ok[2], rx[2], ry[2];      // movement reference per finger slot
    int remx, remy;                   // sub-pixel remainders (1/256 px)
    int wheel_acc;                    // two-finger drag, touch units
    int held;                         // buttons held by the pad click (bit 0 left, 1 right)
    int clicked;                      // the pad was clicked during this touch
    uint16_t ts; int ts_ok;           // report timestamp (5.33 us units)
    // the current touch, for taps
    int touching, max_fingers, travel;
    uint32_t touch_start_ms;
};
struct tp_ev {
    int dx, dy;               // pixels
    int wheel;                // clicks, + = up
    uint8_t down, up;         // buttons pressed / released by this report (bit 0 left, 1 right)
};
#define TP_W 1920             // DS4 touch coordinates: x 0..1919, y 0..942
#define TP_H 943

void tpad_init(struct tpad *t);
// One DS4 input report in the USB layout (report 0x01; bt_pads.c turns the
// Bluetooth 0x11 report into it). now_ms = arrival time (for taps). Returns
// 1 when e holds something to deliver.
int  tpad_ds4(struct tpad *t, const uint8_t *d, unsigned n, uint32_t now_ms, struct tp_ev *e);
// Lift everything (pad gone, or the program in front takes the touchpad):
// releases held buttons. Returns 1 when e holds a release.
int  tpad_release(struct tpad *t, struct tp_ev *e);

// Read-only published manifest policy; safe under the input lock.
int touchpad_mouse_enabled(void);

#ifndef HOST
// Foreground only, before input polling: publish manifest policy for the
// core-zero Bluetooth path, which must not inspect loader/game tables.
void touchpad_foreground_frame(void);
// Kernel glue (gamepad.c calls these for DS4 pads; weak no-ops there).
void gamepad_touch_hook(int slot, const uint8_t *d, unsigned n);
void gamepad_touch_gone(int slot);
#endif

#endif
