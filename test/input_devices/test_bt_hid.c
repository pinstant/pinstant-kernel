#include "bt/bt_hid.h"
#include "inputdev.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static const uint8_t keyboard[] = {
    5,    1,    9,    6,    0xa1, 1,    5,    7,    0x19, 0xe0, 0x29,
    0xe7, 0x15, 0,    0x25, 1,    0x75, 1,    0x95, 8,    0x81, 2,
    0x95, 1,    0x75, 8,    0x81, 1,    0x95, 6,    0x75, 8,    0x15,
    0,    0x25, 0x65, 0x19, 0,    0x29, 0x65, 0x81, 0,    0xc0};
static const uint8_t nkro[] = {
    5,    1,    9,    6,    0xa1, 1,    0x85, 2,    5,    7,    0x19,
    0xe0, 0x29, 0xe7, 0x15, 0,    0x25, 1,    0x75, 1,    0x95, 8,
    0x81, 2,    0x19, 4,    0x29, 19,   0x95, 16,   0x81, 2,    0x85,
    3,    0x19, 20,   0x29, 27,   0x95, 8,    0x81, 2,    0xc0};
static const uint8_t mouse_desc[] = {
    5,    1,    9,    2,    0xa1, 1,    9, 1,    0xa1, 0,    5, 9,    0x19,
    1,    0x29, 3,    0x15, 0,    0x25, 1, 0x95, 3,    0x75, 1, 0x81, 2,
    0x95, 1,    0x75, 5,    0x81, 3,    5, 1,    9,    0x30, 9, 0x31, 9,
    0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 3,    0x81, 6, 0xc0, 0xc0};
static int key(const uint8_t keys[32], int u) {
  return !!(keys[u / 8] & (1u << (u % 8)));
}
int main(void) {
  struct bt_hid h;
  uint8_t keys[32], boot[8];
  struct hid_mouse_state mouse;
  assert(!bt_hid_parse(&h, keyboard, sizeof keyboard) && h.keyboard &&
         !h.mouse);
  uint8_t report[8] = {2, 0, 4, 5};
  assert(bt_hid_decode(&h, report, 8, keys, &mouse) == 1);
  assert(key(keys, 4) && key(keys, 5) && key(keys, 225));
  bt_hid_boot_report(keys, boot);
  assert(boot[0] == 2 && boot[2] == 4 && boot[3] == 5);
  report[2] = 1;
  assert(bt_hid_decode(&h, report, 8, keys, &mouse) == -2);
  assert(bt_hid_decode(&h, report, 3, keys, &mouse) < 0);
  assert(!bt_hid_parse(&h, nkro, sizeof nkro));
  uint8_t r2[] = {2, 2, 3, 128};
  assert(bt_hid_decode(&h, r2, sizeof r2, keys, &mouse) == 1 && key(keys, 4) &&
         key(keys, 5) && key(keys, 19) && key(keys, 225));
  uint8_t r3[] = {3, 1};
  assert(bt_hid_decode(&h, r3, sizeof r3, keys, &mouse) == 1 && key(keys, 4) &&
         key(keys, 20));
  memset(r2 + 1, 0, 3);
  assert(bt_hid_decode(&h, r2, sizeof r2, keys, &mouse) == 1 && !key(keys, 4) &&
         key(keys, 20));
  assert(!bt_hid_parse(&h, mouse_desc, sizeof mouse_desc) && h.mouse &&
         !h.keyboard);
  uint8_t mr[] = {5, 254, 3, 255};
  assert(bt_hid_decode(&h, mr, sizeof mr, keys, &mouse) == 2 &&
         mouse.buttons == 5 && mouse.dx == -2 && mouse.dy == 3 &&
         mouse.wheel == -1);
  uint8_t composite[sizeof nkro + sizeof mouse_desc + 2];
  memcpy(composite, nkro, sizeof nkro);
  composite[sizeof nkro] = 0x85;
  composite[sizeof nkro + 1] = 1;
  memcpy(composite + sizeof nkro + 2, mouse_desc, sizeof mouse_desc);
  assert(!bt_hid_parse(&h, composite, sizeof composite) && h.keyboard &&
         h.mouse);
  uint8_t mid[] = {1, 1, 10, 246, 1};
  assert(bt_hid_decode(&h, mid, sizeof mid, keys, &mouse) == 2 &&
         mouse.dx == 10 && mouse.dy == -10);
  assert(bt_hid_decode(&h, r3, sizeof r3, keys, &mouse) == 1 && key(keys, 20));
  // Actual routing backend shares player8 without changing source identities.
  uint32_t k = inputdev_connect("bt:keyboard", IDEV_KEYBOARD, IDEV_BT, 0, 1, 2,
                                "BT keyboard", 8),
           m = inputdev_connect("bt:mouse", IDEV_MOUSE, IDEV_BT, 1, 3, 4,
                                "BT mouse", 8);
  inputdev_keys(k, keys);
  inputdev_mouse(m, mouse.dx, mouse.dy, mouse.wheel, mouse.buttons);
  struct input_player_state state;
  assert(!inputdev_player(7, &state) && state.devices == 2 &&
         state.flags == 6 && key(state.keys, 20) && state.mouse_x == 10);
  inputdev_disconnect(k);
  inputdev_disconnect(m);
  assert(!inputdev_player(7, &state) && !state.devices && !state.mouse_buttons);
  bt_hid_boot(&h, 1, 0);
  report[2] = 4;
  assert(bt_hid_decode(&h, report, 8, keys, &mouse) == 1 && key(keys, 4));
  bt_hid_boot(&h, 0, 1);
  assert(bt_hid_decode(&h, mr, sizeof mr, keys, &mouse) == 2);
  // Truncated descriptors and random short items must never overrun.
  for (size_t n = 0; n < sizeof composite; n++)
    bt_hid_parse(&h, composite, n);
  uint32_t rng = 12345;
  uint8_t fuzz[128];
  for (int i = 0; i < 20000; i++) {
    for (int j = 0; j < 128; j++) {
      rng = rng * 1664525 + 1013904223;
      fuzz[j] = (uint8_t)(rng >> 24);
    }
    size_t n = (rng >> 16) % 129;
    if (bt_hid_parse(&h, fuzz, n) == 0)
      bt_hid_decode(&h, fuzz, n, keys, &mouse);
  }
  puts("production BT HID: keyboard arrays/modifiers/report IDs/NKRO, relative "
       "mouse, composite reports, boot fallback, player8/hotplug and20000 "
       "malformed fixtures passed");
}
