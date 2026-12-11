// bt_hcd.h - walk a Broadcom/Cypress .hcd patch file (docs/bt-design.md,
// chip bring-up): a sequence of HCI commands, each opcode (LE16), length,
// parameters, normally 0xFC4C "write RAM" records ending with 0xFC4E
// "launch RAM". Pure C (test/bt_host). GPL-2.0-or-later (this project). Agent G.
#ifndef BT_HCD_H
#define BT_HCD_H
#include <stdint.h>
#include <stddef.h>

struct hcd_cmd { uint16_t opcode; uint8_t len; const uint8_t *params; };

// The record at *off: 1 (off advanced), 0 at the clean end,
// -1 malformed (a record running past the end).
int hcd_next(const uint8_t *f, size_t n, size_t *off, struct hcd_cmd *c);
// Check a whole file: records, -1 malformed, -2 no launch (0xFC4E) record.
int hcd_check(const uint8_t *f, size_t n);

#define HCD_WRITE_RAM  0xFC4C
#define HCD_LAUNCH_RAM 0xFC4E
#endif
