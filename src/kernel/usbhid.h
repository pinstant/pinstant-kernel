#ifndef USBHID_H
#define USBHID_H

#include <stdint.h>

// Minimal xHCI + USB HID keyboard driver for the Pi 400's built-in keyboard.
//
// Brings up the USB3 (xHCI) controller at 0x7e100000, walks the root hub to
// find a connected device, sets it up as a standard 6-byte-report keyboard,
// and polls its interrupt endpoint. All MMIO is guarded behind #ifndef HOST
// so a host build (-DHOST) compiles it as a no-op.
//
// usbhid_poll() fills `report` with the merged state of every keyboard, as an
// 8-byte HID boot-keyboard report:
//   report[0] = modifier byte (bit0=LCtrl bit1=LShift bit2=LAlt
//               bit4=RCtrl bit5=RShift bit6=RAlt)
//   report[1] = reserved
//   report[2..7] = up to 6 pressed keys (HID usage IDs)
// Keys tapped and released since the previous call are included once, so a
// quick tap between two polls is never lost.
// Returns 1 if the state changed since the last call, 0 otherwise.
void usbhid_bt_keyboard(int dev,const uint8_t report[8]);
uint8_t usbhid_bt_keyboard_mods(int dev);    // its modifiers as the system sees them (hometap.h)
int  usbhid_home_taps(void);                 // clean Windows-key taps since the last call (homekey_frame)
int usbhid_device_active(uint32_t id,int on); // disable/re-enable one input function
int usbhid_init(void);
int usbhid_poll(unsigned char *report);
// Remote input injection (agent B): hold these keys (8-byte boot report) on
// top of the real keyboards until the next call; all zero releases them.
void usbhid_inject(const unsigned char *report);
// agent F hook (remote.c): 1 = a changed report usbhid_poll() hasn't handed out
// yet; remote key queues wait for it so taps never merge into one state.
int usbhid_unread(void);
// The device a key or pad button last went down on (or a stick moved past
// the deadzone): 0 = keyboard, 1 = pad (then *pad_kind = PAD_KIND_*).
// Keyboard until either happens. For button hints (PIN ABI rc7).
int  input_last_device(int *pad_kind);
void input_note_pad(int pad_kind);            // gamepad.c: a real pad (USB or Bluetooth) was used
// (agent E) ms since a physical USB keyboard key, pad press / stick or mouse
// move (not the remote's virtual devices); -1 = none since boot. /v1/status.
int64_t input_physical_idle_ms(void);
void    input_note_physical(void);   // a real device was used (gamepad.c: USB and Bluetooth pads)

#endif
