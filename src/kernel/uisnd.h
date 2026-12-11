// uisnd.h - Pinstant UI sound set: short, quiet, original navigation sounds
// synthesised in code (no samples, no libm). Rendered once into RAM, then
// played as one-shot samples (kernel: audio_ui_sound; SDK shells:
// libpinshell's pin_shell_ui_sound; identical copy in runtime/libpinshell).
// SPDX-License-Identifier: MIT
#ifndef UISND_H
#define UISND_H
#include <stdint.h>

// Same numbering as PIN_SHELL_SOUND_* in pin_shell.h.
enum {
    UISND_MOVE = 0,      // focus moved (very soft tick)
    UISND_SELECT,        // A / Enter on an item (two-note up blip)
    UISND_BACK,          // B / Esc (two-note down blip)
    UISND_TAB,           // tab switched (bumpers, Left/Right on the tab bar)
    UISND_ERROR,         // not possible / failed (low double pulse)
    UISND_LAUNCH,        // a game starts (rising three notes)
    UISND_BOOT,          // console start (C-E-G-C chime)
    UISND_COUNT
};
#define UISND_RATE 48000 // mono s16

int  uisnd_frames(int id);                 // length in frames (0 = unknown id)
void uisnd_render(int id, int16_t *out);   // writes uisnd_frames(id) samples

#endif
