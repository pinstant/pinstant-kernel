// bt_pads.h - Bluetooth pad specifics (docs/bt-design.md): turn the HIDP
// input reports of a DualShock 4 and a Switch Pro controller (and pads that
// copy it, such as the GameSir T4n Lite) into the USB report layouts that
// gamepad.c already decodes, and build their Bluetooth output reports (DS4
// light bar / rumble with its CRC32; Switch subcommands). Pure C
// (test/bt_host). GPL-2.0-or-later (this project). Agent G.
#ifndef BT_PADS_H
#define BT_PADS_H
#include <stdint.h>
#include <stddef.h>

#define HIDP_DATA_IN    0xA1      // HIDP DATA | Input, on the interrupt channel
#define HIDP_DATA_OUT   0xA2      // HIDP DATA | Output
#define HIDP_GET_FEATURE 0x43     // HIDP GET_REPORT | Feature, on the control channel

enum { BTPAD_DS4 = 1, BTPAD_SWITCH = 2 };

// An interrupt-channel frame (starting 0xA1): the USB-style report for
// gamepad_report() in out. Returns its length, 0 if it's not an input report
// gamepad.c decodes (subcommand replies, unknown IDs).
size_t btpad_input(int kind, const uint8_t *p, size_t n, uint8_t *out, size_t cap);

// DS4: the control-channel request that switches it to full 0x11 reports
// (a GET_REPORT of feature 0x02). Returns its length.
size_t ds4_enable_full(uint8_t *out, size_t cap);
// DS4: output report 0x11 (rumble small/big 0-255, light bar RGB), with
// the HIDP byte first and the CRC32 at the end, for the interrupt channel.
size_t ds4_output(uint8_t *out, size_t cap, uint8_t small, uint8_t big, uint8_t r, uint8_t g, uint8_t b);

// Switch Pro: a subcommand (output report 0x01: counter, neutral rumble,
// subcommand id, arguments) with the HIDP byte first. *counter advances.
size_t sw_subcmd(uint8_t *out, size_t cap, uint8_t *counter, uint8_t id, const uint8_t *args, size_t alen);
#define SW_SC_MODE   0x03          // input report mode: 0x30 = full
#define SW_SC_LEDS   0x30          // player lights
#define SW_SC_RUMBLE 0x48          // enable vibration
// A subcommand reply (input 0x21): its subcommand id and ack, or -1.
int sw_reply(const uint8_t *p, size_t n, uint8_t *id, uint8_t *ack);

uint32_t bt_crc32(uint32_t crc, const uint8_t *p, size_t n);
#endif
