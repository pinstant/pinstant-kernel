/* pin_input_abi.h - INP1: per-program input options (OS 7.2).
 *
 * Programs use pin_input.h; libpin is the only caller of this table.
 *  - PIN_INPUT_F_TEXT: the kernel sends PIN_EV_TEXT after each key press it
 *    turns into a character under the keyboard's layout (Settings >
 *    Devices): code = the key's HID usage, value = the Unicode code point,
 *    value2 = the KEY_DOWN's repeat count. Never for Ctrl / Alt / GUI
 *    chords (AltGr is a layout key) nor for control characters.
 *  - PIN_INPUT_F_PAD_DEADZONE: pad axes (PIN_EV_PAD_AXIS and input_pad)
 *    come with a deadzone, rescaled to the full range past it, so a resting
 *    stick reads 0. Defaults 8000 (sticks) and 2000 (triggers).
 * Both are off for a program until it asks (old packages see nothing new).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_INPUT_ABI_H
#define PINSTANT_PIN_INPUT_ABI_H
#include <stdint.h>

#define PIN_INPUT_ABI 0x494e5031u      /* INP1: pin_boot.get_abi(PIN_INPUT_ABI, sizeof(struct pin_input_api)) */

#ifndef PIN_EV_TEXT
#define PIN_EV_TEXT 8                  /* code = HID usage, value = Unicode code point, value2 = repeat */
#endif

#define PIN_INPUT_F_TEXT         (1u << 0)
#define PIN_INPUT_F_PAD_DEADZONE (1u << 1)

#define PIN_INPUT_DEADZONE_STICK   8000
#define PIN_INPUT_DEADZONE_TRIGGER 2000

struct pin_input_api {
    uint32_t abi_major, abi_minor, size, reserved;   /* PIN_INPUT_ABI, 0, sizeof */
    int (*set_flags)(uint32_t flags);                /* this program's PIN_INPUT_F_*: 0 */
    int (*pad_deadzone)(uint32_t stick, uint32_t trigger);   /* 0..30000 each, 0 = default: 0 */
};

#endif
