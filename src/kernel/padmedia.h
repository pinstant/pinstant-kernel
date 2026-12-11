// padmedia.h - the pad shortcut for the OS media session (docs/media-session.md):
// with Start + Select held, RB = next, LB = previous, A = play/pause, LT / RT =
// volume down / up (repeats while held). Only while a media session exists.
// The game never sees the combo: a Start or Select press is held back for a
// short window while the other may follow; alone (or tapped) it reaches the
// game as before, a little later. A filter between gamepad.c's events and the
// program's queue (abi.c). Pure: host test test/padmedia.
// Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#ifndef PADMEDIA_H
#define PADMEDIA_H

#include <stdint.h>

#define PADMEDIA_WINDOW_MS   120    // how long a lone Start / Select waits for its partner
#define PADMEDIA_REPEAT_MS   400    // volume: first repeat after
#define PADMEDIA_RATE_MS     150    // ... then every
#define PADMEDIA_VOL_STEP    4096   // 1/16 of full volume

// what the filter sees and emits (gamepad.h's struct pad_event fields)
struct pm_event { uint8_t type, slot; uint16_t code; int32_t value; };
enum { PM_BUTTON = 1, PM_AXIS = 2 };                 // = PADEV_BUTTON / PADEV_AXIS; others pass through

struct padmedia_io {
    void (*emit)(void *ctx, const struct pm_event *e);   // to the program
    void (*command)(void *ctx, uint32_t cmd, int step);  // PIN_MEDIA_CMD_*; VOLUME: step = -1 / +1
    void *ctx;
};

void padmedia_reset_slot(unsigned slot); // source reassignment/removal cancels pending chord
void padmedia_reset(void);                          // a new program in front: nothing held back
// One event from the pads. active = a media session exists.
void padmedia_input(const struct padmedia_io *io, const struct pm_event *e, uint32_t now_ms, int active);
// Once per frame: held-back presses whose window ran out go to the program; volume repeats.
void padmedia_tick(const struct padmedia_io *io, uint32_t now_ms, int active);

#endif
