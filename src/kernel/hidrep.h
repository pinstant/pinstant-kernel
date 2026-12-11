// hidrep.h - a small HID report-descriptor parser (HID 1.11, 6.2.2) and
// field extraction for mice (and, later, Bluetooth HID keyboards / pads).
// Pure C, no kernel dependencies: host-tested in test/hidrep_host.
// GPL-2.0-or-later (this project). Agent G.
#ifndef HIDREP_H
#define HIDREP_H

#include <stdint.h>
#include <stddef.h>

struct hid_fld {                 // one value in an input report
    uint16_t bit;                // offset in the report, after the report ID byte
    uint8_t  size;               // bits (1..32); 0 = absent
    uint8_t  sign;               // logical minimum < 0: sign-extend
    uint8_t  rel;                // relative (input item bit 2)
};

struct hid_mouse {
    uint8_t  id;                 // report ID, 0 = the device uses none
    uint8_t  nbtn;               // buttons (page 9, usage 1..nbtn)
    uint16_t btn_bit;            // first button's bit
    struct hid_fld x, y, wheel, pan;
    uint16_t bytes;              // the report's length (without the ID byte)
};

// Find a mouse: the input report with relative X and Y (Generic Desktop
// 0x30 / 0x31), its buttons (Button page), wheel (0x38) and AC Pan (Consumer
// 0x238). 0 found, -1 none / malformed.
int hid_find_mouse(const uint8_t *desc, size_t n, struct hid_mouse *m);

// The HID boot-protocol mouse: buttons byte, X, Y (8-bit signed), wheel if
// the device sends a 4th byte.
void hid_boot_mouse(struct hid_mouse *m);

struct hid_mouse_state { uint32_t buttons; int32_t dx, dy, wheel, pan; };

// Decode one input report (as received: with the ID byte if m->id).
// 0 ok, -1 not this report (other ID) or too short.
int hid_mouse_decode(const struct hid_mouse *m, const uint8_t *rep, size_t len, struct hid_mouse_state *o);

// Extract `size` bits at `bit` (little-endian), sign-extended if `sign`.
int32_t hid_bits(const uint8_t *p, size_t len, unsigned bit, unsigned size, int sign);

#endif
