// oskeys.h - the console's OS keys: the one list of keys and pad buttons that
// belong to the OS and never reach a program, on any path (events, held key
// state, pad state, player state). GPL-2.0-or-later.
//
//   keyboard (HID page 7 usages):
//     0x4A        Home              homekey.c (short = mini-dash, hold = dashboard)
//     0x7F..0x81  Mute, Volume Up / Down   volkeys.c
//     0xE8..0xFF  media keys (0xE8 play/pause .. 0xEB next) and the reserved
//                 rest of the page        media.c
//   pad: Guide (PIN_PAD_GUIDE, bit 17)  homekey.c
//   (The Windows key as Home is a clean TAP only, withheld by hometap.c; as
//   a modifier it is the program's.)
//
// Where it is applied: inputdev.c (the game routes), abi.c poll_input (the
// shell route), abi_event_push_ex (every event, last), a_input_keys /
// a_input_pad / a_input_player (every state read).
// test/homekey_host/test_os_keys.py walks them.
#ifndef OSKEYS_H
#define OSKEYS_H
#include <stdint.h>

#define OSKEY_PAD_GUIDE_BIT 17
#define OSKEY_PAD_MASK (1u << OSKEY_PAD_GUIDE_BIT)

static inline int oskey_kbd(unsigned usage)
{
    return usage == 0x4A || (usage >= 0x7F && usage <= 0x81) || (usage >= 0xE8 && usage <= 0xFF);
}
// Clears every OS key from a 256-bit held-key map.
static inline void oskey_strip_map(uint8_t keys[32])
{
    for (unsigned u = 0; u < 256; u++)
        if (oskey_kbd(u)) keys[u >> 3] &= (uint8_t)~(1u << (u & 7));
}
#endif
