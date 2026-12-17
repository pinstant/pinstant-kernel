// The physical identity and the assigned player are deliberately independent.
// All writers/readers inherit USB; callers must not acquire NET underneath it.
// GPL-2.0-or-later.
#include "oskeys.h"
#include "inputdev.h"
#include "gamepad.h"
#include "subsystem_guard.h"
#include <stdio.h>
#include <string.h>
struct entry {
  struct input_device d;
  uint8_t keys[32], tap[32], legacy_tap[32], blocked_keys[32];
  uint32_t buttons, tap_buttons, mouse_buttons, mouse_tap;
  uint32_t legacy_buttons, legacy_mouse;
  int16_t axis[6];
  uint32_t blocked_buttons, blocked_mouse;
  uint32_t blocked_axes;
  int kind, mouse_capable;
  int64_t x, y, wheel;
  int rx, ry; // pointer speed remainders (1/100 counts)
};
static struct entry E[INPUTDEV_MAX];
static int64_t motion[INPUT_PLAYERS][3];
static uint32_t player_epoch[INPUT_PLAYERS];
static uint32_t pad_id[INPUT_PLAYERS], next_id = 1, generation,
                                       settings_generation = 1, last_keyboard;
const int input_speed_steps[INPUT_SPEED_STEPS] = {25, 50, 75, 100, 125, 150, 200, 250, 300};
static struct entry *find(uint32_t id) {
  if (!id)
    return 0;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E[i].d.id == id)
      return E + i;
  return 0;
}
uint32_t inputdev_connect(const char *key, int kind, int source, int backend,
                          uint16_t vid, uint16_t pid, const char *name,
                          int player) {
  USB_GUARD;
  if (!key || !key[0] || kind < 1 || kind > 3)
    return 0;
  struct entry *e = 0;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E[i].d.id && !strcmp(E[i].d.key, key)) {
      e = E + i;
      break;
    }
  if (!e)
    for (int i = 0; i < INPUTDEV_MAX; i++)
      if (!E[i].d.id) {
        e = E + i;
        break;
      }
  // Never recycle a different physical identity merely because it unplugged.
  if (!e)
    for (int i = 0; i < INPUTDEV_MAX; i++)
      if (!E[i].d.connected && E[i].d.source == IDEV_VIRTUAL) {
        e = E + i;
        memset(e, 0, sizeof *e);
        break;
      }
  if (!e || (!e->d.id && next_id > 65535))
    return 0;
  if (!e->d.id) {
    e->d.id = next_id++;
    snprintf(e->d.key, sizeof e->d.key, "%s", key);
    e->d.player = player >= 1 && player <= 8 ? player : 1;
    e->d.player_auto = source != IDEV_VIRTUAL;
    if (source != IDEV_VIRTUAL && strncmp(key, "pad:", 4))
      settings_generation++;
  } else if (!e->d.connected && e->d.player_auto && player >= 1 && player <= 8)
    e->d.player = player; // Auto: the caller's choice (first free) at each connect
  if (!e->d.connected) {
    generation++;
    if (kind == IDEV_PAD) player_epoch[e->d.player-1]++;
  }
  e->d.connected = 1;
  e->d.present = 1;
  e->d.kind = kind;
  e->d.source = source;
  e->d.backend = backend;
  e->d.vid = vid;
  e->d.pid = pid;
  snprintf(e->d.name, sizeof e->d.name, "%s", name ? name : "");
  return e->d.id;
}
void inputdev_set_name(uint32_t id, const char *name) {
  USB_GUARD;
  struct entry *e = find(id);
  if (e && e->d.present && name && name[0] && strcmp(e->d.name, name)) {
    snprintf(e->d.name, sizeof e->d.name, "%s", name);
    generation++;
  }
}
void inputdev_disconnect(uint32_t id) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.present)
    return;
  struct input_device d = e->d;
  if (d.connected && d.kind == IDEV_PAD) player_epoch[d.player-1]++;
  memset(e, 0, sizeof *e);
  e->d = d;
  e->d.connected = 0;
  e->d.present = 0;
  generation++;
}
int inputdev_enable(uint32_t id, int on) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.present)
    return -1;
  if (e->d.kind == IDEV_PAD && e->d.connected != !!on) player_epoch[e->d.player-1]++;
  e->d.connected = !!on;
  memset(e->keys, 0, sizeof e->keys);
  memset(e->tap, 0, sizeof e->tap);
  memset(e->legacy_tap, 0, sizeof e->legacy_tap);
  e->buttons = e->tap_buttons = e->mouse_buttons = e->mouse_tap = e->legacy_buttons = e->legacy_mouse = 0;
  memset(e->axis, 0, sizeof e->axis);
  generation++;
  return 0;
}
int inputdev_list(struct input_device *out, int max, int all) {
  USB_GUARD;
  int n = 0;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E[i].d.id && (all || E[i].d.connected)) {
      if (out && n < max)
        out[n] = E[i].d;
      n++;
    }
  return n < max ? n : max;
}
int inputdev_get(uint32_t id, struct input_device *out) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !out)
    return -1;
  *out = e->d;
  return 0;
}
static int assign(struct entry *e, int player);
// A player chosen for a device fixes it there (Auto is off from then on).
int inputdev_assign(uint32_t id, int player) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || player < 1 || player > 8)
    return -1;
  if (e->d.player_auto) {
    e->d.player_auto = 0;
    if (e->d.source != IDEV_VIRTUAL)
      settings_generation++;
  }
  return assign(e, player);
}
static int assign(struct entry *e, int player) {
  if (e->d.player != player) {
    if (e->d.connected && e->d.kind == IDEV_PAD) {
      player_epoch[e->d.player-1]++; player_epoch[player-1]++;
    }
    e->d.player = player;
    memset(e->tap, 0, sizeof e->tap);
    memset(e->legacy_tap, 0, sizeof e->legacy_tap);
    e->tap_buttons = e->mouse_tap = e->legacy_buttons = e->legacy_mouse = 0;
    memcpy(e->blocked_keys, e->keys, sizeof e->keys);
    e->blocked_buttons = e->buttons;
    e->blocked_mouse = e->mouse_buttons;
    e->blocked_axes = 63;
    generation++;
    if (e->d.source != IDEV_VIRTUAL)
      settings_generation++;
  }
  return 0;
}
uint32_t inputdev_generation(void) {
  USB_GUARD;
  return generation;
}
extern int os_settings_home_key(int which) __attribute__((weak));   // the editing Home key is the OS's while that choice is on
void inputdev_keyboard(uint32_t id, const uint8_t report[8]) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.connected)
    return;
  uint8_t keys[32] = {0};
  for (int i = 0; i < 8; i++)
    if (report[0] & (1u << i))
      keys[(224 + i) / 8] |= 1u << i;
  for (int i = 2; i < 8; i++) {
    unsigned u = report[i];
    if (u >= 4 && (u != 0x4a || (os_settings_home_key && !os_settings_home_key(1 /* OS_HOME_EDIT_HOME */))) && u < 224)
      keys[u / 8] |= 1u << (u % 8);
  }
  inputdev_keys(id, keys);
}
void inputdev_keys(uint32_t id, const uint8_t input[32]) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.connected || !input)
    return;
  uint8_t keys[32];
  memcpy(keys, input, 32);
  oskey_strip_map(keys);   // Home, volume, media: the OS's (oskeys.h)
  for (int i = 0; i < 32; i++)
    if (keys[i] & ~e->keys[i])
      last_keyboard = id; // text entry follows the keyboard typed on last
  for (int i = 0; i < 32; i++) {
    e->tap[i] |= keys[i] & ~e->keys[i];
    e->legacy_tap[i] |= keys[i] & ~e->keys[i];
    e->keys[i] = keys[i];
    e->blocked_keys[i] &= keys[i];
  }
}
extern void inputhint_mouse(int64_t dx, int64_t dy, int64_t wheel, uint32_t pressed) __attribute__((weak));
void inputdev_mouse(uint32_t id, int64_t dx, int64_t dy, int64_t wheel,
                    uint32_t buttons) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.connected)
    return;
  e->x += dx;
  e->y += dy;
  e->wheel += wheel;
  if (inputhint_mouse)                     // HNT1: the mouse as the device used last
    inputhint_mouse(dx, dy, wheel, buttons & ~e->mouse_buttons);
  e->mouse_tap |= buttons & ~e->mouse_buttons;
  e->legacy_mouse |= buttons & ~e->mouse_buttons;
  e->mouse_buttons = buttons;
  e->blocked_mouse &= buttons;
  motion[e->d.player - 1][0] += dx;
  motion[e->d.player - 1][1] += dy;
  motion[e->d.player - 1][2] += wheel;
}
// DS4 touch mouse belongs to its existing controller identity/assignment.
// Down then up in one report remains a tap for both independent consumers.
void inputdev_pad_mouse(int slot,int64_t dx,int64_t dy,int64_t wheel,
                        uint32_t down,uint32_t up) {
  USB_GUARD;
  if(slot<0||slot>=INPUT_PLAYERS)return;
  struct entry *e=find(pad_id[slot]);
  if(!e||!e->d.connected||e->d.kind!=IDEV_PAD)return;
  e->mouse_capable=1;
  uint32_t held=e->mouse_buttons|down;
  if(down)inputdev_mouse(e->d.id,0,0,0,held);
  inputdev_mouse(e->d.id,dx,dy,wheel,held&~up);
}
static int inputdev_default_pad_player(int source, int slot) {
  if (source == IDEV_VIRTUAL) return slot + 1;
  unsigned used = 0;
  for (int i=0;i<INPUTDEV_MAX;i++)
    if (E[i].d.connected && E[i].d.kind==IDEV_PAD && E[i].d.source!=IDEV_VIRTUAL && E[i].d.id!=pad_id[slot])
      used |= 1u << (E[i].d.player - 1);
  for (int p=0;p<8;p++) if (!(used & (1u<<p))) return p+1;
  return 1;
}
uint32_t inputdev_pad_bind(int slot, const char *key, int source, uint16_t vid,
                           uint16_t pid, const char *name) {
  USB_GUARD;
  if (slot < 0 || slot >= 8)
    return 0;
  uint32_t id =
      inputdev_connect(key, IDEV_PAD, source, slot, vid, pid, name,
        inputdev_default_pad_player(source, slot));
  if (pad_id[slot] != id) {
    inputdev_disconnect(pad_id[slot]);
    pad_id[slot] = id;
  }
  return id;
}
void inputdev_pad(int slot, uint32_t buttons, const int16_t axis[6], int kind,
                  int source) {
  USB_GUARD;
  if (slot < 0 || slot >= 8)
    return;
  struct entry *e = find(pad_id[slot]);
  if (!e) {
    char key[48];
    snprintf(key, sizeof key, "pad:%d:%d", source, slot);
    inputdev_pad_bind(slot, key, source, 0, 0, "Controller");
    e = find(pad_id[slot]);
  }
  if (!e)
    return;
  buttons &= ~OSKEY_PAD_MASK;   // Guide: the OS's (oskeys.h)
  e->tap_buttons |= buttons & ~e->buttons;
  e->legacy_buttons |= buttons & ~e->buttons;
  e->buttons = buttons;
  e->blocked_buttons &= buttons;
  e->kind = kind;
  memcpy(e->axis, axis, sizeof e->axis);
  for (int a = 0; a < 6; a++)
    if (axis[a] > -2000 && axis[a] < 2000)
      e->blocked_axes &= ~(1u << a);
}
void inputdev_pad_gone(int slot) {
  USB_GUARD;
  if (slot >= 0 && slot < 8) {
    inputdev_disconnect(pad_id[slot]);
    pad_id[slot] = 0;
  }
}
int inputdev_pad_touch_speed(int slot) {
  USB_GUARD;
  if (slot < 0 || slot >= INPUT_PLAYERS) return INPUT_TOUCH_DEFAULT;
  struct entry *e = find(pad_id[slot]);
  if (!e || !e->d.connected || e->d.kind != IDEV_PAD) return INPUT_TOUCH_DEFAULT;
  if (!e->d.touch_speed) {
    e->d.touch_speed=INPUT_TOUCH_DEFAULT;
    generation++;
    if (e->d.source != IDEV_VIRTUAL) settings_generation++;
  }
  return e->d.touch_speed;
}
int inputdev_set_touch_speed(uint32_t id, int percent) {
  USB_GUARD;
  struct entry *e=find(id);
  if (!e || e->d.kind != IDEV_PAD || !e->d.touch_speed || percent < INPUT_TOUCH_MIN || percent > INPUT_TOUCH_MAX) return -1;
  if (percent != e->d.touch_speed) {
    e->d.touch_speed=percent;
    generation++;
    if (e->d.source != IDEV_VIRTUAL) settings_generation++;
  }
  return 0;
}
// ---- per-device settings (the Devices tab) ----
static void setting_changed(struct entry *e) {
  generation++;
  if (e->d.source != IDEV_VIRTUAL)
    settings_generation++;
}
static int free_pad_player(const struct entry *self) {
  unsigned used = 0;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E + i != self && E[i].d.connected && E[i].d.kind == IDEV_PAD && E[i].d.source != IDEV_VIRTUAL)
      used |= 1u << (E[i].d.player - 1);
  for (int p = 0; p < 8; p++)
    if (!(used & (1u << p)))
      return p + 1;
  return 1;
}
int inputdev_set_player(uint32_t id, int player) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || player < 0 || player > 8 || (!player && e->d.source == IDEV_VIRTUAL))
    return -1;
  int was = e->d.player_auto;
  e->d.player_auto = !player;
  if (!player)
    player = e->d.kind == IDEV_PAD ? free_pad_player(e) : 1;
  if (was != e->d.player_auto)
    setting_changed(e);
  return assign(e, player);
}
int inputdev_set_mouse_speed(uint32_t id, int percent) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || percent < input_speed_steps[0] || percent > input_speed_steps[INPUT_SPEED_STEPS - 1])
    return -1;
  if (percent == INPUT_SPEED_DEFAULT)
    percent = 0;
  if (percent != e->d.mouse_speed) {
    e->d.mouse_speed = percent;
    e->rx = e->ry = 0;
    setting_changed(e);
  }
  return 0;
}
static int scale(int v, int pc, int *rem) {
  int64_t t = (int64_t)v * pc + *rem, q = t / 100;
  *rem = (int)(t - q * 100);
  return (int)q;
}
void inputdev_mouse_scale(uint32_t id, int *dx, int *dy) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || !e->d.mouse_speed || !dx || !dy)
    return;
  *dx = scale(*dx, e->d.mouse_speed, &e->rx);
  *dy = scale(*dy, e->d.mouse_speed, &e->ry);
}
static int layout_of(const struct entry *e, int pad_kind) {
  if (e && e->d.pad_layout)
    return e->d.pad_layout;
  if (!pad_kind && e)
    pad_kind = e->kind ? e->kind : e->d.vid == 0x057e ? PAD_KIND_SWITCH : 0;
  return pad_kind == PAD_KIND_SWITCH ? INPUT_LAYOUT_NINTENDO : INPUT_LAYOUT_XBOX;
}
int inputdev_button_layout(uint32_t id) {
  USB_GUARD;
  return layout_of(find(id), 0);
}
int inputdev_set_button_layout(uint32_t id, int layout) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || e->d.kind != IDEV_PAD || (layout != INPUT_LAYOUT_XBOX && layout != INPUT_LAYOUT_NINTENDO))
    return -1;
  if (layout != e->d.pad_layout) {
    e->d.pad_layout = layout;
    setting_changed(e);
  }
  return 0;
}
int inputdev_pad_swap(int slot, int pad_kind) {
  USB_GUARD;
  if (slot < 0 || slot >= INPUT_PLAYERS)
    return 0;
  struct entry *e = find(pad_id[slot]);
  return layout_of(e, pad_kind) == INPUT_LAYOUT_NINTENDO;
}
int inputdev_kbd_layout(uint32_t id) {
  USB_GUARD;
  struct entry *e = find(id);
  if (e && e->d.source == IDEV_VIRTUAL)
    return INPUT_KBD_US;
  return e && e->d.kbd_layout ? e->d.kbd_layout : INPUT_KBD_UK;
}
int inputdev_set_kbd_layout(uint32_t id, int layout) {
  USB_GUARD;
  struct entry *e = find(id);
  if (!e || e->d.kind != IDEV_KEYBOARD || e->d.source == IDEV_VIRTUAL || layout <= 0 || layout >= INPUT_KBD_N)
    return -1;
  if (layout != e->d.kbd_layout) {
    e->d.kbd_layout = layout;
    setting_changed(e);
  }
  return 0;
}
int inputdev_text_layout(void) { return inputdev_kbd_layout(last_keyboard); }
uint32_t inputdev_pad_id(int slot) {
  USB_GUARD;
  return slot >= 0 && slot < 8 ? pad_id[slot] : 0;
}
int inputdev_pad_player(int slot) {
  USB_GUARD;
  struct entry *e = find(inputdev_pad_id(slot));
  return e ? e->d.player : 0;
}
static int player_sample(unsigned player, struct input_player_state *out, int legacy) {
  USB_GUARD;
  if (player >= 8 || !out)
    return -1;
  memset(out, 0, sizeof *out);
  out->size = sizeof *out;
  out->mouse_x = motion[player][0];
  out->mouse_y = motion[player][1];
  out->mouse_wheel = motion[player][2];
  for (int i = 0; i < INPUTDEV_MAX; i++) {
    struct entry *e = E + i;
    if (!e->d.connected || e->d.player != (int)player + 1)
      continue;
    out->devices++;
    out->flags |= e->d.kind == IDEV_PAD        ? 1u
                  : e->d.kind == IDEV_KEYBOARD ? 2u
                                               : 4u;
    if(e->mouse_capable)out->flags|=4u;
    for (int j = 0; j < 32; j++) {
      uint8_t *tap = legacy ? e->legacy_tap : e->tap;
      out->keys[j] |= (e->keys[j] | tap[j]) & ~e->blocked_keys[j];
      tap[j] = 0;
    }
    uint32_t *tap_buttons = legacy ? &e->legacy_buttons : &e->tap_buttons;
    out->buttons |= (e->buttons | *tap_buttons) & ~e->blocked_buttons;
    *tap_buttons = 0;
    if (e->d.kind == IDEV_PAD) {
      if (!out->pad_kind && e->kind) { out->pad_kind = e->kind; out->pad_source = e->d.source; }
      for (int a = 0; a < 6; a++) {
        int v = e->blocked_axes & (1u << a) ? 0 : e->axis[a],
            old = out->axis[a];
        if ((v < 0 ? -v : v) > (old < 0 ? -old : old))
          out->axis[a] = (int16_t)v;
      }
    }
    uint32_t *mouse_tap = legacy ? &e->legacy_mouse : &e->mouse_tap;
    out->mouse_buttons |= (e->mouse_buttons | *mouse_tap) & ~e->blocked_mouse;
    *mouse_tap = 0;
  }
  return 0;
}

int inputdev_player(unsigned player, struct input_player_state *out) { return player_sample(player,out,0); }
int inputdev_player_legacy(unsigned player, struct input_player_state *out) { return player_sample(player,out,1); }
uint32_t inputdev_player_epoch(unsigned player) { USB_GUARD; return player<8?player_epoch[player]:0; }

void inputdev_clear_taps(void) {
  USB_GUARD;
  for (int i = 0; i < INPUTDEV_MAX; i++) {
    struct entry *e = E + i;
    memset(e->tap, 0, sizeof e->tap);
    memset(e->legacy_tap, 0, sizeof e->legacy_tap);
    e->tap_buttons = e->mouse_tap = e->legacy_buttons = e->legacy_mouse = 0;
    memcpy(e->blocked_keys, e->keys, sizeof e->keys);
    e->blocked_buttons = e->buttons;
    e->blocked_mouse = e->mouse_buttons;
    e->blocked_axes = 63;
  }
}

uint32_t inputdev_lookup(const char *key) {
  USB_GUARD;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E[i].d.id && !strcmp(E[i].d.key, key))
      return E[i].d.id;
  return 0;
}
uint32_t inputdev_settings_generation(void) {
  USB_GUARD;
  return settings_generation;
}
static void replace_id(uint32_t old, uint32_t id) {
  for (int i = 0; i < 8; i++)
    if (pad_id[i] == old)
      pad_id[i] = id;
}
int inputdev_restore(const struct input_device *saved) {
  USB_GUARD;
  if (!saved || !saved->id || saved->id > 65535 || saved->player < 1 ||
      saved->player > 8 || saved->kind < 1 || saved->kind > 3)
    return -1;
  if ((saved->source == IDEV_USB && strncmp(saved->key, "usb:", 4)) ||
      (saved->source == IDEV_BT && strncmp(saved->key, "bt:", 3)) ||
      saved->source == IDEV_VIRTUAL)
    return -1;
  struct entry *target = 0;
  for (int i = 0; i < INPUTDEV_MAX; i++)
    if (E[i].d.id && !strcmp(E[i].d.key, saved->key)) {
      target = E + i;
      break;
    }
  struct entry *occupied = find(saved->id);
  if (occupied && occupied != target) {
    while (find(next_id))
      next_id++;
    if (next_id > 65535)
      return -1;
    uint32_t old = occupied->d.id;
    occupied->d.id = next_id++;
    replace_id(old, occupied->d.id);
  }
  if (!target) {
    for (int i = 0; i < INPUTDEV_MAX; i++)
      if (!E[i].d.id) {
        target = E + i;
        break;
      }
    if (!target)
      return -1;
    target->d = *saved;
    if (saved->kind != IDEV_PAD || saved->touch_speed < INPUT_TOUCH_MIN || saved->touch_speed > INPUT_TOUCH_MAX) target->d.touch_speed=0;
    target->d.connected = target->d.present = 0;
    target->d.mouse_speed = target->d.pad_layout = target->d.kbd_layout = 0;
  } else {
    uint32_t old = target->d.id;
    target->d.id = saved->id;
    replace_id(old, saved->id);
    target->d.player = saved->player;
    if (saved->touch_speed >= INPUT_TOUCH_MIN && saved->touch_speed <= INPUT_TOUCH_MAX && saved->kind == IDEV_PAD)
      target->d.touch_speed = saved->touch_speed;
  }
  // Settings a saved file may not have (older files): absent means off/default.
  target->d.player_auto = !!saved->player_auto;
  if (saved->mouse_speed >= input_speed_steps[0] && saved->mouse_speed <= input_speed_steps[INPUT_SPEED_STEPS - 1] &&
      saved->mouse_speed != INPUT_SPEED_DEFAULT)
    target->d.mouse_speed = saved->mouse_speed;
  if (saved->kind == IDEV_PAD && (saved->pad_layout == INPUT_LAYOUT_XBOX || saved->pad_layout == INPUT_LAYOUT_NINTENDO))
    target->d.pad_layout = saved->pad_layout;
  if (saved->kind == IDEV_KEYBOARD && saved->kbd_layout > 0 && saved->kbd_layout < INPUT_KBD_N)
    target->d.kbd_layout = saved->kbd_layout;
  if (next_id <= saved->id)
    next_id = saved->id + 1;
  generation++;
  return 0;
}

void inputdev_player_colour(int player, uint8_t rgb[3]) {
  static const uint8_t colours[8][3] = {{0, 0, 96},   {96, 0, 0},  {0, 96, 0},
                                        {96, 16, 48}, {0, 80, 80}, {96, 48, 0},
                                        {64, 0, 96},  {64, 64, 64}};
  if (!rgb)
    return;
  memcpy(rgb, colours[player >= 1 && player <= 8 ? player - 1 : 0], 3);
}
