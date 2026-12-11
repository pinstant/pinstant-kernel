// Public device metadata only: never link keys. GPL-2.0-or-later.
#ifndef BT_MANAGE_H
#define BT_MANAGE_H
#include <stdint.h>
#include "bt/bt_fail.h"
struct bt_device_info {
  uint8_t addr[6];
  char name[64];
  int connected, paired, supported, state;
  uint32_t input_id, keyboard_id, mouse_id;
  // The last attempt to connect it, started from the Devices list, failed:
  // where (BT_FAIL_*, bt/bt_fail.h) and the stack's code (0 = none).
  // Cleared by a new attempt, a connection, Forget, and a restart.
  int failed;
  uint8_t fail_stage, fail_code;
  uint32_t found_order;  // found by this scan: 1 = first found, larger = later; 0 = not
};
int bt_devices_scanning(void);  // a scan started from the Devices list is still running
int bt_devices(struct bt_device_info *out, int max);
int bt_devices_scan(void);
enum { BT_DEVICE_CONNECT = 1, BT_DEVICE_DISCONNECT = 2, BT_DEVICE_FORGET = 3 };
int bt_device_action(const uint8_t addr[6],
                     int action);       // queued; never waits for a connection
uint32_t bt_devices_notice(char *out,int max);
int bt_pair_prompt(char *out, int max); // screen only, never log
void bt_manage_found(const uint8_t addr[6], uint32_t cls, const char *name);
void bt_manage_found_le(const uint8_t addr[6], uint8_t atype, unsigned appearance, int hid, const char *name);
void bt_manage_tick(void);
#endif
