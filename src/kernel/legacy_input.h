/* Assigned-player routing for already-built ABI clients. GPL-2.0-or-later. */
#ifndef LEGACY_INPUT_H
#define LEGACY_INPUT_H
#include "inputdev.h"
#include "padmedia.h"
struct legacy_input {
    struct input_player_state previous[8];
    uint32_t buttons[8], filtered_taps[8], epoch[8];
    int16_t axis[8][6];
    uint16_t kind[8], source[8];
    int mouse_ready, neutral, media_active;
    // docs/minidash-tabs.md: pad buttons the OS takes (never reach the
    // program, as events or state), and the presses it took since last read
    uint32_t steal, stolen, tab_held;
};
typedef void (*legacy_emit_fn)(void *, int type, int device, int code, int value, int value2);
typedef void (*legacy_pad_fn)(void *, const struct pm_event *);
void legacy_input_reset(struct legacy_input *);
void legacy_input_visible(struct legacy_input *, unsigned player, struct input_player_state *, int media_active);
void legacy_input_neutral(struct legacy_input *, uint8_t keys[32], void *, legacy_emit_fn);
void legacy_input_sample(struct legacy_input *, uint8_t keys[32], void *, legacy_emit_fn, legacy_pad_fn);
// The same for players [0, count) read from OS players base + i (Pinstant
// Duo: a copy's player 0 is OS player copy + 1); the others read as absent.
void legacy_input_sample_ex(struct legacy_input *, unsigned base, unsigned count, uint8_t keys[32], void *, legacy_emit_fn, legacy_pad_fn);
void legacy_input_pad_emitted(struct legacy_input *, const struct pm_event *);
#endif
