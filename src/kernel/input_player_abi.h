/* rc15 appended wire contract; canonical SDK pin_abi.h. SPDX-License-Identifier: MIT */
#ifndef INPUT_PLAYER_ABI_H
#define INPUT_PLAYER_ABI_H
#include <stdint.h>
#define PIN_INPUT_PLAYERS 8
#define PIN_PLAYER_F_PAD 1u
#define PIN_PLAYER_F_KEYBOARD 2u
#define PIN_PLAYER_F_MOUSE 4u
struct pin_player_state {
    uint32_t size, flags, buttons, devices;
    int16_t axis[6];
    uint16_t pad_kind, pad_source;
    uint8_t keys[32];
    int64_t mouse_x, mouse_y, mouse_wheel;
    uint32_t mouse_buttons, reserved;
    uint64_t reserved2[2];
};
_Static_assert(sizeof(struct pin_player_state) == 112, "rc15 player snapshot");
#endif
