// vinput.h - virtual input devices (docs/virtual-input.md): keyboards, mice
// and gamepads created by a privileged program or the remote tools, fed
// into the same input path as USB devices. GPL-2.0-or-later (this project).
#ifndef VINPUT_H
#define VINPUT_H

#include <stdint.h>
#include <stddef.h>

// ---- pure part (test/vinput_host) ------------------------------------------

enum { VIN_KEYBOARD = 1, VIN_MOUSE = 2, VIN_PAD = 3 };           // = PIN_VDEV_*
enum { VEV_KEY = 1, VEV_MOUSE_MOVE, VEV_MOUSE_BUTTON, VEV_MOUSE_WHEEL, VEV_PAD_BUTTON, VEV_PAD_AXIS };  // = PIN_VEV_*
struct vin_ev { uint16_t type, code; int32_t value, value2; };   // = struct pin_vev

#define VIN_MAX        8          // devices in all
#define VIN_PER_OWNER  4
#define VIN_RATE       1000       // events per second per device
#define VIN_BURST      256
#define VIN_NAME       32
#define VIN_PAD_AXES   6
#define VIN_OWNER_REMOTE ((uintptr_t)1)   // the remote tools (pinctl); programs use their prog pointer

// Where events go. The kernel wires the real input stack; the host test
// records calls.
struct vin_sink {
    void (*kbd_report)(const uint8_t rep[8]);                  // merged report of every virtual keyboard
    int  (*pad_attach)(int kind, int want);                    // slot or -1
    int  (*pad_set)(int slot, uint32_t buttons, const int16_t axis[VIN_PAD_AXES]);
    void (*pad_detach)(int slot);
    void (*mouse)(int type, int code, int value, int value2);  // VEV_MOUSE_*
    void (*note_used)(int dev, int pad_kind);                  // input_last_device: 0 keyboard, 1 pad
};

struct vin_dev {
    int used;
    uint16_t gen;
    uintptr_t owner;
    int type, pad_kind, slot;
    char name[VIN_NAME];
    uint8_t rep[8];               // keyboards: boot report (mods, 0, 6 keys)
    uint32_t buttons;             // pads
    int16_t axis[VIN_PAD_AXES];
    uint32_t tokens_x1000;        // rate limiter (milli-events)
    uint64_t last_refill_us, last_event_us;
    uint32_t drops;
    int64_t mouse_x,mouse_y,mouse_wheel;
    int held;                     // something is down (for idle release)
};

struct vin {
    struct vin_sink sink;
    struct vin_dev dev[VIN_MAX];
    uintptr_t revoked[VIN_MAX];   // owners refused after a revoke (until vin_owner_gone)
    uint32_t drops_total;
};

void vin_init(struct vin *v, const struct vin_sink *s);
// Create: handle > 0, or -1 bad args, -2 over a limit / no pad slot, -3 revoked.
int  vin_create(struct vin *v, uintptr_t owner, int type, int pad_kind, int player, const char *name, uint64_t now_us);
// Push n events (in order, applied together): how many were applied, or < 0
// (-1 bad handle / not the owner).
int  vin_push(struct vin *v, uintptr_t owner, int h, const struct vin_ev *ev, int n, uint64_t now_us);
int  vin_release(struct vin *v, uintptr_t owner, int h);    // everything held goes up
int  vin_destroy(struct vin *v, uintptr_t owner, int h);
void vin_owner_gone(struct vin *v, uintptr_t owner);        // exit / crash / force-close: release + destroy all
int  vin_revoke_all(struct vin *v);                          // the player's Revoke: count destroyed
// Remote owner idle rules: nothing sent for 5 s -> release, 60 s -> destroy.
void vin_idle(struct vin *v, uint64_t now_us);
int  vin_count(const struct vin *v);
// Merge the keyboards' reports (exposed for the test).
void vin_kbd_merge(const struct vin *v, uint8_t out[8]);

// ---- kernel part ------------------------------------------------------------
#ifndef VINPUT_HOST
struct prog;
void vinput_init(void);
// Every pause point of the front program (guest_frame): idle rules, mouse delivery.
void vinput_frame(struct prog *front);
// A program ended (exit, crash, watcher close): release and destroy its devices.
void vinput_owner_gone(struct prog *p);
// The remote tools (net/remote.c): set the remote keyboard's whole report;
// pad buttons / axes on the remote pad (created on first use, kind PAD_KIND_*,
// 0 = keep). 0 ok.
int  vinput_remote_kbd(const uint8_t rep[8]);
int  vinput_remote_pad(int kind, uint32_t buttons, uint32_t mask, int axis, int axis_value);
int  vinput_remote_release(void);
// A remote-owned virtual mouse (created on first use): VEV_MOUSE_MOVE (dx, dy),
// VEV_MOUSE_BUTTON (code 0 left / 1 right / 2 middle, value = down),
// VEV_MOUSE_WHEEL (value = clicks, + = up). 0 ok.
int  vinput_remote_mouse(int type, int code, int value, int value2);
// Indicator for the mini-dash / dashboard: "name (owner id)" lines, count.
int  vinput_active(char (*names)[48], int max);
int  vinput_revoke_all(void);
int vinput_device_disconnect(uint32_t id);
// Real mice (usbhid.c, later Bluetooth HID): VEV_MOUSE_MOVE / _BUTTON /
// _WHEEL into the same queue as virtual mice. Agent G hook.
void vinput_hw_mouse(int type, int code, int value, int value2);
// The built-in Quake (quake_glue.c, no program to deliver to): take the
// queued mouse events instead. Returns how many.
int  vinput_mouse_drain(struct vin_ev *out, int max);
// ABI (proposal, docs/virtual-input-abi.patch): caller = cur; needs PIN_PERM_INPUT_INJECT.
int  vinput_abi_create(const void *desc);
int  vinput_abi_push(int h, const void *ev, uint32_t n);
int  vinput_abi_release(int h);
int  vinput_abi_destroy(int h);
#endif

#endif
