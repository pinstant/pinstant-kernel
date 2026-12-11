// Standard HID keyboard/mouse report decoding; no transport or logging.
// GPL-2.0-or-later.
#ifndef BT_HID_H
#define BT_HID_H
#include "../hidrep.h"
#include <stddef.h>
#include <stdint.h>
#define BT_HID_KEYS 288
struct bt_hid_field {
  uint16_t bit, usage;
  uint8_t size, array, report;
};
struct bt_hid {
  struct bt_hid_field field[BT_HID_KEYS];
  int fields, reports, uses_ids, keyboard, mouse;
  uint8_t report_id[16], keys[16][32];
  struct hid_mouse mouse_layout;
};
int bt_hid_parse(struct bt_hid *h, const uint8_t *descriptor, size_t n);
void bt_hid_boot(struct bt_hid *h, int keyboard, int mouse);
// Bits1 keyboard /2 mouse;0 unrelated report;-1 malformed/short,-2 rollover.
int bt_hid_decode(struct bt_hid *h, const uint8_t *report, size_t n,
                  uint8_t keys[32], struct hid_mouse_state *mouse);
void bt_hid_boot_report(const uint8_t keys[32], uint8_t report[8]);
#endif
