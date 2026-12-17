// Input registry and player routing. GPL-2.0-or-later.
#ifndef INPUTDEV_H
#define INPUTDEV_H
#include <stdint.h>
#define INPUTDEV_MAX 64
#define INPUT_PLAYERS 8
#define INPUT_TOUCH_DEFAULT 75
#define INPUT_TOUCH_MIN 25
#define INPUT_TOUCH_MAX 150
#define INPUT_TOUCH_STEP 5
#define INPUT_SPEED_DEFAULT 100
// Pointer speed steps (percent) offered by the Devices tab.
#define INPUT_SPEED_STEPS 9
extern const int input_speed_steps[INPUT_SPEED_STEPS];
// Gamepad button layout: where A is. Nintendo swaps A/B and X/Y.
enum { INPUT_LAYOUT_DEFAULT = 0, INPUT_LAYOUT_XBOX = 1, INPUT_LAYOUT_NINTENDO = 2 };
// Keyboard layouts for text entry (keylayout.c); games always get HID usages.
enum { INPUT_KBD_DEFAULT = 0, INPUT_KBD_US, INPUT_KBD_UK, INPUT_KBD_DE, INPUT_KBD_FR, INPUT_KBD_N };
enum { IDEV_KEYBOARD = 1, IDEV_MOUSE = 2, IDEV_PAD = 3 };
enum { IDEV_USB = 0, IDEV_VIRTUAL = 1, IDEV_BT = 2 };
struct input_device {
  uint32_t id;
  int kind, source, player, connected, present, backend;
  uint16_t vid, pid;
  int touch_speed;  // 0 = no observed touchpad; otherwise percent, identity-persistent
  // Per-device settings (Devices tab), identity-persistent like the player:
  int player_auto;  // 1: the player is chosen again at each connect (first free)
  int mouse_speed;  // pointer speed percent; 0 = 100
  int pad_layout;   // INPUT_LAYOUT_*: 0 = the pad type's own
  int kbd_layout;   // INPUT_KBD_*: 0 = the Pinstant default (UK)
  char name[64], key[64];
};
// Same wire shape as the proposed size-tagged public player snapshot.
struct input_player_state {
  uint32_t size, flags, buttons, devices;
  int16_t axis[6];
  uint16_t pad_kind, pad_source;
  uint8_t keys[32];
  int64_t mouse_x, mouse_y, mouse_wheel;
  uint32_t mouse_buttons, reserved;
  uint64_t reserved2[2];
};
_Static_assert(sizeof(struct input_player_state) == 112,
               "player snapshot layout");
uint32_t inputdev_connect(const char *key, int kind, int source, int backend,
                          uint16_t vid, uint16_t pid, const char *name,
                          int default_player);
// A late descriptor only changes the display label, never routing or settings.
void inputdev_set_name(uint32_t id, const char *name);
void inputdev_disconnect(uint32_t id);
int inputdev_enable(uint32_t id, int on);
int inputdev_list(struct input_device *out, int max, int include_disconnected);
int inputdev_get(uint32_t id, struct input_device *out);
int inputdev_assign(uint32_t id, int player); // 1..8; identity never changes
uint32_t inputdev_generation(void);
uint32_t inputdev_lookup(const char *key);
uint32_t inputdev_settings_generation(void);
int inputdev_restore(const struct input_device *saved);
void inputdev_settings_poll(void);
void inputdev_clear_taps(
    void); // overlay transition: suppress held inputs until released
void inputdev_keys(uint32_t id, const uint8_t keys[32]);
void inputdev_keyboard(uint32_t id, const uint8_t report[8]);
void inputdev_mouse(uint32_t id, int64_t dx, int64_t dy, int64_t wheel,
                    uint32_t buttons);
void inputdev_pad(int slot, uint32_t buttons, const int16_t axis[6], int kind,
                  int source);
uint32_t inputdev_pad_bind(int slot, const char *key, int source, uint16_t vid,
                           uint16_t pid, const char *name);
void inputdev_pad_gone(int slot);
// Combined controller touch mouse follows the controller player/identity.
void inputdev_pad_mouse(int slot,int64_t dx,int64_t dy,int64_t wheel,
                        uint32_t down,uint32_t up);
// Used only by a real touchpad report; discovers support and returns its setting.
int inputdev_pad_touch_speed(int slot);
int inputdev_set_touch_speed(uint32_t id, int percent);
uint32_t inputdev_pad_id(int slot);
// Player: 1..8 fixes it; 0 = Auto (the first free player, again at each connect).
int inputdev_set_player(uint32_t id, int player);
// Mouse pointer speed: scales one report's motion (remainders carried).
int inputdev_set_mouse_speed(uint32_t id, int percent);
void inputdev_mouse_scale(uint32_t id, int *dx, int *dy);
// Gamepad button layout: effective INPUT_LAYOUT_XBOX/NINTENDO for the UI,
// and whether the pad in `slot` (of gamepad kind pad_kind) swaps A/B, X/Y.
int inputdev_button_layout(uint32_t id);
int inputdev_set_button_layout(uint32_t id, int layout);
int inputdev_pad_swap(int slot, int pad_kind);
// Keyboard layout: effective INPUT_KBD_* of a keyboard, and of the keyboard
// typed on last (virtual keyboards are always US: remote.c sends US usages).
int inputdev_kbd_layout(uint32_t id);
int inputdev_set_kbd_layout(uint32_t id, int layout);
int inputdev_text_layout(void);
// keylayout.c: the character a key types (ASCII; 0 = none), '\b' and '\r' too.
int keylayout_char(int layout, unsigned usage, unsigned mods);
// The same, as a Unicode code point: also the keys that type £ ß é ü € ... (the OS keyboard, osk_core.c).
int keylayout_cp(int layout, unsigned usage, unsigned mods);
const char *keylayout_name(int layout);
int inputdev_pad_player(int slot);
void inputdev_player_colour(int player, uint8_t rgb[3]);
uint32_t inputdev_player_epoch(unsigned player); // pad membership/remap generation
int inputdev_player_legacy(unsigned player, struct input_player_state *out); // separate tap cursor
int inputdev_player(unsigned player,
                    struct input_player_state *out); // zero-based
#endif
