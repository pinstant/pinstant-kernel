#ifndef GAMEPAD_H
#define GAMEPAD_H
// gamepad.c - USB gamepads: report decoding + a standard mapping.
// The USB side (enumeration, endpoints, hot-plug) is in usbhid.c; this file
// is pure data handling so it builds and is tested on the host
// (test/gamepad). GPL-2.0-or-later. Xbox protocol details follow Linux
// drivers/input/joystick/xpad.c; PlayStation report layouts follow Linux
// hid-playstation.c; Switch Pro follows hid-nintendo.c (all GPL-2.0).

#include <stdint.h>

#define PAD_MAX 8

// Buttons (bit numbers; == PIN_PAD_* in the ABI proposal, test/audio/abi_proposal.md)
enum {
    PAD_A, PAD_B, PAD_X, PAD_Y, PAD_LB, PAD_RB, PAD_BACK, PAD_START,
    PAD_LS, PAD_RS, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_LT, PAD_RT,
    PAD_MISC, PAD_GUIDE, PAD_NBUTTONS
};
enum { PAD_AX_LX, PAD_AX_LY, PAD_AX_RX, PAD_AX_RY, PAD_AX_LT, PAD_AX_RT, PAD_NAXES };
enum { PAD_KIND_NONE, PAD_KIND_GENERIC, PAD_KIND_XBOX360, PAD_KIND_XBOXONE,
       PAD_KIND_PS4, PAD_KIND_PS5, PAD_KIND_SWITCH };

struct pad_state {
    uint32_t buttons;                 // 1 << PAD_*
    int16_t  axis[PAD_NAXES];         // sticks -32768..32767 (+Y down), triggers 0..32767
    uint16_t kind, vid, pid;
};

// Events for consumers (ABI, Quake, kbd). Every consumer keeps its own cursor.
enum { PADEV_BUTTON = 1, PADEV_AXIS, PADEV_ADDED, PADEV_REMOVED };
struct pad_event {
    uint8_t  type, slot;
    uint16_t code;                    // PAD_* / PAD_AX_* / kind
    int32_t  value;
};

// ---- called by usbhid.c ----
// Which kind is this interface? (class/subclass/protocol of the interface,
// device VID/PID). 0 = not a pad (or a HID device to decide by descriptor).
int  gamepad_kind(uint16_t vid, uint16_t pid, uint8_t cls, uint8_t sub, uint8_t proto);
// A HID interface: is its report descriptor a joystick / gamepad?
int  gamepad_hid_is_pad(const uint8_t *rdesc, unsigned len);
// Claim a slot (-1 = all 8 in use). rdesc is needed for PAD_KIND_GENERIC.
int  gamepad_attach(int kind, uint16_t vid, uint16_t pid, const uint8_t *rdesc, unsigned rlen);
// The same with the pad's source (PAD_SRC_USB / PAD_SRC_BLUETOOTH): a
// Bluetooth pad gets no USB init / ack packets and PADEV_ADDED says so.
int  gamepad_attach_src(int kind, uint16_t vid, uint16_t pid, const uint8_t *rdesc, unsigned rlen, int src);
// ---- called by vinput.c (virtual pads) ----
// PADEV_ADDED's value says where a pad comes from (= PIN_DEV_SOURCE_*).
enum { PAD_SRC_USB = 0, PAD_SRC_VIRTUAL = 1, PAD_SRC_BLUETOOTH = 2 };
// Claim slot `want` (0..7), or the first free one if want < 0. -1 = busy.
int  gamepad_attach_virtual(int kind, int want);
// The whole state of a virtual pad: same change rules and events as a USB
// report (GUIDE counted for the OS, never an app event). 0 ok.
int  gamepad_set_state(int slot, uint32_t buttons, const int16_t axis[PAD_NAXES]);
int  gamepad_source(int slot);          // PAD_SRC_*, -1 empty
void gamepad_detach(int slot);
int gamepad_set_active(int slot,int on);
// One interrupt-IN report.
void gamepad_report(int slot, const uint8_t *data, unsigned len);
// Packets to send on the interrupt-OUT endpoint: after attach (init), and in
// reply to reports (acks). Returns length (0 = none); call until 0.
unsigned gamepad_out_packet(int slot, uint8_t *buf, unsigned cap);

// ---- consumers ----
int  gamepad_count(void);
int  gamepad_state(int slot, struct pad_state *out);   // 0 ok, -1 empty slot
// Copy events since *cursor (start a cursor with gamepad_cursor()).
// Overflowed cursors skip ahead to the oldest event kept.
uint32_t gamepad_cursor(void);
int  gamepad_events(uint32_t *cursor, struct pad_event *out, int max);
// Logical keys for the kernel UI (kbd.h K_*): d-pad / left stick -> arrows,
// A/Start -> K_USE (Enter), B -> K_ESC, Back -> K_MENU (Tab), X -> K_FIRE.
unsigned gamepad_keys(void);
unsigned gamepad_merge_keys(unsigned kb);   // kbd_poll: keyboard | pads, press edges kept per device
// Guide presses since the last call (the system overlay key).
int  gamepad_guide_taken(void);
int  gamepad_guide_down(void);              // Guide held on any pad (homekey.c)

// ---- generic HID report descriptor parsing (exposed for the tests) ----
#define HIDF_MAX 48
struct hid_field {
    uint8_t  report_id;
    uint16_t bit, size;               // offset within the report (after the id byte)
    uint16_t page, usage;
    int32_t  lmin, lmax;
    uint8_t  role, index;             // what it maps to (GF_*), button number / axis
};
enum { GF_NONE, GF_BUTTON, GF_AXIS, GF_HAT, GF_TRIGGER };
struct hid_map {
    int nfields;
    int uses_ids;
    struct hid_field f[HIDF_MAX];
};
int hid_parse_pad(const uint8_t *rdesc, unsigned len, struct hid_map *m);   // -> fields mapped
void hid_decode_pad(const struct hid_map *m, const uint8_t *r, unsigned len, struct pad_state *s);

// Nintendo button layout (Devices tab) in effect: A/B and X/Y swapped.
int gamepad_swapped(int slot);
int gamepad_last_swapped(void);   // of the pad used last
#endif
