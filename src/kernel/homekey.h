// homekey.h - the Home key (keyboard HID 0x4A) and the pad Guide button:
// a short press opens / closes the mini-dash, a hold of HOME_HOLD_MS goes to
// the full dashboard. The hold fires while the key is still down; its release
// then does nothing. GPL-2.0-or-later (this project). Agent G.
#ifndef HOMEKEY_H
#define HOMEKEY_H

#include <stdint.h>

#define HOME_HOLD_MS 600

enum { HOMEKEY_KBD = 0, HOMEKEY_PAD = 1 };

// Keyboard: abi.c's poll_input and the mini-dash's frame report the Home
// key's level from every HID report they read (repeats are ignored).
void homekey_key(int src, int down);
// A Home key delivered as a HID usage of its own (consumer page AC Home,
// 0x0C / 0x223). Any core; it only counts.
void homekey_usage(unsigned page, unsigned usage, int down);
// The foreground, once a frame: presses since the last call, *down = held now.
int  homekey_usage_take(int *down);
// Once per frame (abi.c's pump, and the mini-dash's paused loop): reads the
// pad Guide state, then runs the short / hold actions.
void homekey_frame(void);

// The logic, clock and pad passed in (host tests): pad_down = Guide held on
// any pad now; pad_presses = Guide presses since the last call (a tap that
// started and ended between two frames still counts).
void homekey_tick(uint32_t now_ms, int pad_down, int pad_presses);

// The actions (loader.c; the host test provides its own).
void loader_overlay_toggle(void);           // short press
void loader_home_hold(void);                // hold

#endif
