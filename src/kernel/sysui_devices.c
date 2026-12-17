// Home Devices tab: identities, assignment and asynchronous Bluetooth actions.
// GPL-2.0-or-later.
#include "bt_manage.h"
#include "../ui/ui_atlas.h"
#include "inputdev.h"
#include "sysui_int.h"
#include "usbhid.h"
#include "vinput.h"
#include <stdio.h>
#include <string.h>
#define ROWS 80
// What a row is, which is also how it is coloured and where it is listed.
enum {
  DS_NEW,        // found by the scan, never paired: info tint, at the top
  DS_CONNECTING, // an attempt is under way: stays where it was, at the top
  DS_FAILED,     // the last attempt failed: error tint
  DS_CONNECTED,  // success tint
  DS_KNOWN       // paired or plugged in before, not connected now: plain
};
struct row {
  struct input_device d;
  struct bt_device_info bt;
  int bluetooth, state;
};
static struct row rows[ROWS], selected;
static int count, focus, top, opt_focus, confirm_focus, adding;
static struct su_list device_list;
static uint64_t focus_key; // the focused row's device, so the focus follows it when rows move
static int row_state(const struct row *r) {
  if (r->d.connected)
    return DS_CONNECTED;
  if (r->bluetooth && r->bt.state)
    return DS_CONNECTING;
  if (r->bluetooth && r->bt.failed)
    return DS_FAILED;
  if (r->bluetooth && !r->bt.paired)
    return DS_NEW;
  return DS_KNOWN;
}
// New first, as asked. Then failed (they want attention), connected, and the
// rest. A device being connected stays where it was until the attempt is
// over (a new one among the new, a known one among the known), so the row
// just chosen does not jump away.
static int row_group(const struct row *r) {
  if (!r->bluetooth)
    return 2; // plugged in: stays put when its input is switched off
  return r->state == DS_FAILED      ? 1
         : r->state == DS_CONNECTED ? 2
         : r->bt.paired             ? 3
                                    : 0;
}
static uint64_t row_key(const struct row *r) {
  if (r->bluetooth) {
    uint64_t k = 1;
    for (int i = 0; i < 6; i++)
      k = k << 8 | r->bt.addr[i];
    return k;
  }
  return ((uint64_t)2 << 48) | r->d.id;
}
// Group order; inside a group, the order rows already had. New devices are
// in the order they were found (never by signal strength), so a new row
// arrives under the earlier new ones and no new row ever moves.
static int row_before(const struct row *a, const struct row *b) {
  int ga = row_group(a), gb = row_group(b);
  if (ga != gb)
    return ga < gb;
  return ga == 0 && a->bt.found_order < b->bt.found_order;
}
static char note[128];
static uint32_t notice_seen;
static const struct su_page options, confirmation;
static void refresh(void) {
  static struct input_device dev[INPUTDEV_MAX];
  static struct bt_device_info bt[32];
  int nd = inputdev_list(dev, INPUTDEV_MAX, 1), nb = bt_devices(bt, 32);
  count = 0;
  for (int i = 0; i < nd && count < ROWS; i++)
    if (dev[i].present) {
      rows[count] = (struct row){.d = dev[i]};
      if (dev[i].source == IDEV_BT)
        for (int k = 0; k < nb; k++)
          if ((bt[k].input_id == dev[i].id || bt[k].keyboard_id == dev[i].id ||
               bt[k].mouse_id == dev[i].id)) {
            rows[count].bt = bt[k];
            rows[count].bluetooth = 1;
            break;
          }
      count++;
    }
  for (int k = 0; k < nb && count < ROWS; k++) {
    int have = 0;
    for (int i = 0; i < count; i++)
      if (rows[i].bluetooth && !memcmp(rows[i].bt.addr, bt[k].addr, 6))
        have = 1;
    // nearby devices are listed once a scan was asked for; one that failed stays listed
    if (have || (!adding && !bt[k].paired && !bt[k].connected && !bt[k].state && !bt[k].failed))
      continue;
    rows[count] = (struct row){.bt = bt[k], .bluetooth = 1};
    rows[count].d.source = IDEV_BT;
    rows[count].d.id = bt[k].input_id;
    if (bt[k].input_id)
      inputdev_get(bt[k].input_id, &rows[count].d);
    // A saved assignment can supply an ID and settings before a device
    // reconnects. Its name still lives in the Bluetooth pairing record.
    if (!rows[count].d.name[0])
      snprintf(rows[count].d.name, sizeof rows[count].d.name, "%s", bt[k].name);
    rows[count].d.connected = bt[k].connected;
    count++;
  }
  for (int i = 0; i < count; i++)
    rows[i].state = row_state(rows + i);
  for (int i = 1; i < count; i++) { // stable insertion sort: nothing moves unless its group or the list above it changes
    struct row r = rows[i];
    int k = i;
    for (; k > 0 && row_before(&r, rows + k - 1); k--)
      rows[k] = rows[k - 1];
    rows[k] = r;
  }
  // The focus stays on the device it was on, wherever that row is now.
  if (focus > 0 && focus_key) {
    int at = -1;
    for (int i = 0; i < count; i++)
      if (row_key(rows + i) == focus_key)
        at = i;
    if (at >= 0)
      focus = at + 1;
  }
  if (focus > count)
    focus = count;
  focus_key = focus > 0 ? row_key(rows + focus - 1) : 0;
}
int su_devices_animating(void) { return bt_devices_scanning(); }
void su_devices_enter(void) {
  device_list = (struct su_list){0};
  focus = top = adding = 0;
  focus_key = 0;
  note[0] = 0;
  refresh();
}
// The line above the list: a pairing prompt, the last notice, or the help.
static const char *message(char prompt[128]) {
  char status[128];
  uint32_t serial = bt_devices_notice(status, sizeof status);
  if (serial != notice_seen) {
    notice_seen = serial;
    snprintf(note, sizeof note, "%s", status);
  }
  // a scan that has ended no longer says it is scanning
  if (adding && !bt_devices_scanning() && (!strncmp(note, "Scanning", 8) || !strncmp(note, "Still scanning", 14))) {
    int fresh = 0;
    for (int i = 0; i < count; i++)
      fresh += rows[i].state == DS_NEW;
    snprintf(note, sizeof note, fresh ? "Scan finished. Choose a new device to pair it" : "Scan finished. No new devices found");
  }
  return bt_pair_prompt(prompt, 128) ? prompt
         : note[0]                   ? note
                   : "A opens a device's settings: player, buttons, speed, layout.";
}
static unsigned mix(unsigned s, const char *t) {
  while (*t)
    s = s * 33 + (unsigned char)*t++;
  return s * 33 + 1;
}
// Everything the tab draws, and nothing else: the panel is redrawn when this
// changes, not on a timer. (inputdev_generation() is deliberately not part
// of it: it also moves for things the list does not show.)
unsigned su_devices_sig(void) {
  refresh();
  char prompt[128];
  unsigned s = mix((unsigned)count * 4 + (unsigned)(adding != 0) * 2 + (unsigned)(bt_devices_scanning() != 0), message(prompt));
  for (int i = 0; i < count; i++) {
    const struct row *r = rows + i;
    s = mix(s, r->d.name);
    s = s * 33 + r->d.id;
    s = s * 33 + (unsigned)r->d.kind * 64 + (unsigned)r->d.source * 16 + (unsigned)(r->d.connected != 0) * 8 + (unsigned)(r->bluetooth != 0) * 4 +
        (unsigned)(r->bt.paired != 0) * 2 + (unsigned)(r->bt.supported != 0);
    s = s * 33 + (unsigned)r->d.player * 4 + (unsigned)(r->bt.state != 0) * 2 + (unsigned)(r->bt.connected != 0);
    s = s * 33 + (unsigned)r->state * 2 + (unsigned)(r->bt.failed != 0);
  }
  return s;
}
static void build_settings(void);
static void open_options(void) {
  selected = rows[focus - 1];
  opt_focus = 0;
  build_settings();
  su_push(&options);
}
void su_devices_input(unsigned nav) {
  refresh();
  int before = focus;
  int used = su_list_input(&device_list, nav, &focus, 1, count, count + 1);
  if (!used) su_list_nav(nav, &focus, count + 1);
  if (!before && focus && device_list.selected < count) focus = device_list.selected + 1;
  focus_key = focus > 0 ? row_key(rows + focus - 1) : 0;
  if (used) return;
  if (nav & SU_BACK) {
    su_pop();
    return;
  }
  if (nav & SU_OK) {
    if (!focus) {
      // While a scan runs the button does nothing: starting another would
      // empty the list of what was just found, under the cursor.
      if (bt_devices_scanning())
        snprintf(note, sizeof note, "Still scanning... put your device in pairing mode");
      else {
        adding = 1;
        snprintf(note, sizeof note,
                 bt_devices_scan()
                     ? "Bluetooth is not ready"
                     : "Scanning... put your device in pairing mode");
      }
    } else if (rows[focus - 1].bluetooth && rows[focus - 1].state == DS_NEW) {
      // A device found by the scan: OK pairs it at once (no menu, no
      // confirmation); a passkey, if it needs one, still shows above.
      const struct row *r = rows + focus - 1;
      if (!r->bt.supported)
        snprintf(note, sizeof note, "This Bluetooth input type is not supported yet");
      else
        snprintf(note, sizeof note, bt_device_action(r->bt.addr, BT_DEVICE_CONNECT)
                                        ? "The device is no longer available"
                                        : "Pairing...");
    } else
      open_options();
    su_dirty();
  }
}
// A row's tint, state word and its colour. The word is always there: the
// colour is never the only sign.
static uint32_t state_tint(int state) {
  return state == DS_NEW || state == DS_CONNECTING ? SU_NEW
         : state == DS_FAILED                       ? SU_ERROR
         : state == DS_CONNECTED                    ? SU_SUCCESS
                                                    : 0;
}
static const char *state_word(const struct row *r) {
  return r->state == DS_NEW          ? "New"
         : r->state == DS_CONNECTING ? (r->bluetooth && !r->bt.paired ? "Pairing..." : "Connecting")
         : r->state == DS_FAILED     ? "Couldn't connect"
         : r->state == DS_CONNECTED  ? "Connected"
         : r->bluetooth              ? "Not connected"
                                     : "Input disabled";
}
// A player badge occupies 44 x 42 px. Keep a gap around the number so
// it stays legible against both the shoulders and the tinted row.
enum { PLAYER_BADGE_W = 44 };
static void player_badge(struct surf *s, int right, int cy, int player, uint32_t bg) {
  if (player < 1 || player > INPUT_PLAYERS)
    return;
  int x = right - PLAYER_BADGE_W, y = cy - 21;
  if (su_icon(s, UI_ICON_USER, x, y, SU_WHITE)) {
    // Recovery builds without the icon atlas.
    su_rrect(s, x + 8, y + 2, 12, 12, 6, SU_WHITE);
    su_rrect(s, x + 2, y + 16, 24, 11, 5, SU_WHITE);
  }
  int cx = right - 12;
  cy += 9;
  su_rrect(s, cx - 14, cy - 14, 28, 28, 14, bg);
  su_rrect(s, cx - 12, cy - 12, 24, 24, 12, SU_RASP_CORE);
  char digit[2] = {(char)('0' + player), 0};
  const struct sfont *font = &sysui_f_small;
  su_text(s, font, cx - su_text_w(font, digit) / 2, cy - font->line / 2, digit, SU_ON_ACCENT, right);
}

const char *su_devices_hints(void) {
  if (!focus) return "[A|Enter] Scan [LR|Q E] Tabs";
  return device_list.active ? "[A|Enter] Select [B|Esc] Leave list [LR|Q E] Tabs" :
                              "[A|Enter] Browse list [B|Esc] Close [LR|Q E] Tabs";
}
int su_devices_at_top(void) { return focus == 0; }
void su_devices_draw(struct surf *s, int y, int bottom, long t, int active) {
  refresh();
  char prompt[128];
  y = su_para(s, &sysui_f_small, SU_MX, y, SU_PW - 2 * SU_MX, 24,
              message(prompt), SU_MIST) +
      16;
  int visible = (bottom - y) / (SU_ROW_H + SU_ROW_GAP);
  if (visible < 1)
    visible = 1;
  if (focus < top)
    top = focus;
  if (focus >= top + visible)
    top = focus - visible + 1;
  if (active && focus && !device_list.active) {
    int first = top ? top : 1, end = top + visible;
    if (end > count + 1) end = count + 1;
    su_list_outline(s, y + (first - top) * (SU_ROW_H + SU_ROW_GAP), end - first);
  }
  for (int i = top; i <= count && i < top + visible; i++) {
    if (!i) {
      // The scan button: a spinner inside it while the scan runs, then
      // "Scan again". Same row, same size, either way.
      int scanning = bt_devices_scanning();
      int ry = y;
      y = su_row(s, y, "Add Bluetooth device", scanning ? 0 : adding ? "Scan again" : 0,
                 active && focus == 0, !scanning);
      if (scanning)
        su_spinner(s, SU_PW - SU_MX - 34, ry + SU_ROW_H / 2, 11, t, SU_RASP_LIGHT);
      continue;
    }
    const struct row *r = rows + i - 1;
    char sub[128];
    const char *kind = r->d.kind == IDEV_KEYBOARD ? "keyboard"
                       : r->d.kind == IDEV_MOUSE  ? "mouse"
                       : r->d.kind == IDEV_PAD    ? "controller"
                                                  : "device";
    const char *source = r->d.source == IDEV_BT        ? "Bluetooth"
                         : r->d.source == IDEV_VIRTUAL ? "Virtual"
                                                       : "USB";
    const char *word = state_word(r);
    uint32_t tint = state_tint(r->state);
    snprintf(sub, sizeof sub, "  \xB7  %s %s%s", source, kind,
             r->bluetooth && !r->bt.supported ? "  \xB7  Unsupported" : "");
    uint32_t bg = active && device_list.active && focus == i ? SU_SLATE : SU_GRAPHITE;
    if (tint)
      // pale on light, deep on dark: the text keeps its contrast. Cyan a little
      // stronger, so it cannot be taken for the green of a connected row.
      bg = su_mix(bg, tint, tint == SU_NEW ? (su_pal.light ? 60 : 84) : (su_pal.light ? 40 : 64));
    if (active && device_list.active && focus == i)
      su_focus_ring(s, SU_MX, y, SU_PW - 2 * SU_MX, SU_ROW_H, SU_ROW_R, SU_CARBON);
    su_rrect(s, SU_MX, y, SU_PW - 2 * SU_MX, SU_ROW_H, SU_ROW_R, bg); // the focused row keeps its state colour
    int right = SU_PW - SU_MX - 18;
    if (r->d.id && r->d.player) {
      player_badge(s, right, y + SU_ROW_H / 2, r->d.player, bg);
      right -= PLAYER_BADGE_W + 12;
    }
    su_text(s, &sysui_f_body, SU_MX + 18, y + 8, r->d.name, SU_WHITE, right);
    // the state word in its colour (the plain text colour on a tinted row
    // would do, but the word is the label: keep it the strongest thing there)
    int wx = su_text(s, &sysui_f_small, SU_MX + 18, y + 42, word, tint ? su_mix(tint, SU_WHITE, su_pal.light ? 90 : 110) : SU_MIST, right);
    su_text(s, &sysui_f_small, wx, y + 42, sub, tint ? su_mix(SU_MIST, SU_WHITE, 80) : SU_MIST, right);
    y += SU_ROW_H + SU_ROW_GAP;
  }
}

// Why it failed, for people: one or two sentences, never the stack's words.
void su_bt_fail_text(int stage, int code, char *out, int n) {
  const char *t;
  if (stage == BT_FAIL_TIMEOUT)
    t = "It took too long to connect. Check that it is switched on and in pairing mode, then try again.";
  else if (stage == BT_FAIL_START)
    t = "Too many Bluetooth devices are connected or connecting. Disconnect one and try again.";
  else
    switch (code) {
    case 0x04: case 0x10:
      t = "It did not answer. Check that it is switched on, in pairing mode and close to the console.";
      break;
    case 0x05: case 0x17: case 0x29:
      t = "Pairing was rejected, or the PIN was wrong. Put it in pairing mode and try again.";
      break;
    case 0x06:
      t = "The device no longer remembers this console. Forget it here, then pair it again.";
      break;
    case 0x08: case 0x22: case 0x3E:
      t = "The connection was lost. It may be out of range or low on battery.";
      break;
    case 0x07: case 0x09: case 0x0A: case 0x0D:
      t = "Too many Bluetooth devices are connected. Disconnect one and try again.";
      break;
    case 0x0B:
      t = "It is already connecting. Wait a moment and try again.";
      break;
    case 0x0E: case 0x0F: case 0x18: case 0x25:
      t = "The device refused the connection. Put it in pairing mode and try again.";
      break;
    case 0x13: case 0x14: case 0x15:
      t = "The device ended the connection, or was switched off.";
      break;
    case 0x11: case 0x1A: case 0x37:
      t = "This type of Bluetooth device is not supported.";
      break;
    default:
      t = stage == BT_FAIL_AUTH || stage == BT_FAIL_PAIR
              ? "Pairing did not finish. Put it in pairing mode and try again."
              : "The connection did not finish. Check that it is switched on and close by, then try again.";
    }
  snprintf(out, (size_t)n, "%s", t);
}
static int base_actions(void) {
  // a device that failed can be forgotten (taken off the list) although it was never paired
  return selected.bluetooth ? (selected.bt.paired || selected.bt.failed ? 2 : 1) : 1;
}
// The device's settings, after its actions; only what applies to it.
enum { SET_PLAYER = 1, SET_LAYOUT, SET_TOUCH, SET_SPEED, SET_KBD };
static int settings[5], nsettings;
static void build_settings(void) {
  nsettings = 0;
  if (!selected.d.id)
    return; // a device never connected has no identity yet: nothing to set
  settings[nsettings++] = SET_PLAYER;
  if (selected.d.kind == IDEV_PAD) {
    settings[nsettings++] = SET_LAYOUT;
    if (selected.d.touch_speed > 0)
      settings[nsettings++] = SET_TOUCH;
  }
  if (selected.d.kind == IDEV_MOUSE)
    settings[nsettings++] = SET_SPEED;
  if (selected.d.kind == IDEV_KEYBOARD && selected.d.source != IDEV_VIRTUAL)
    settings[nsettings++] = SET_KBD;
}
static int action_count(void) { return base_actions() + nsettings; }
static int setting_at(int n) { return n >= base_actions() && n - base_actions() < nsettings ? settings[n - base_actions()] : 0; }
static const char *setting_value(int n, char *out, int len) {
  struct input_device *d = &selected.d;
  switch (setting_at(n)) {
  case SET_PLAYER:
    return d->player_auto ? "Auto" : "Manual";
  case SET_LAYOUT:
    return inputdev_button_layout(d->id) == INPUT_LAYOUT_NINTENDO ? "Nintendo (A right)" : "Xbox (A bottom)";
  case SET_TOUCH:
    snprintf(out, (size_t)len, "%d%%", d->touch_speed);
    return out;
  case SET_SPEED:
    snprintf(out, (size_t)len, "%d%%", d->mouse_speed ? d->mouse_speed : INPUT_SPEED_DEFAULT);
    return out;
  case SET_KBD:
    return keylayout_name(inputdev_kbd_layout(d->id));
  }
  return 0;
}
// One step of a setting: Right / OK forward, Left back (wrapping, but a slider stops).
static int step(int cur, const int *seq, int n, int dir, int wrap) {
  int at = 0;
  for (int i = 0; i < n; i++)
    if (seq[i] == cur) at = i;
  at += dir;
  if (at < 0) at = wrap ? n - 1 : 0;
  if (at >= n) at = wrap ? 0 : n - 1;
  return seq[at];
}
static void change_setting(int what, int dir, int wrap) {
  struct input_device *d = &selected.d;
  switch (what) {
  case SET_PLAYER: { // Auto, then players 1-4 (a fixed 5-8 set elsewhere steps from Auto / 4)
    static const int seq[] = {0, 1, 2, 3, 4};
    int virt = d->source == IDEV_VIRTUAL;
    int cur = d->player_auto ? 0 : d->player > 4 ? (dir > 0 ? 4 : virt ? 1 : 0) : d->player;
    if (d->player > 4 && !d->player_auto) {
      inputdev_set_player(d->id, dir > 0 ? (virt ? 1 : 0) : 4);
      break;
    }
    inputdev_set_player(d->id, step(cur, seq + virt, 5 - virt, dir, 1));
    break;
  }
  case SET_LAYOUT:
    inputdev_set_button_layout(d->id, inputdev_button_layout(d->id) == INPUT_LAYOUT_NINTENDO ? INPUT_LAYOUT_XBOX : INPUT_LAYOUT_NINTENDO);
    break;
  case SET_TOUCH: {
    int v = d->touch_speed + dir * INPUT_TOUCH_STEP;
    if (v < INPUT_TOUCH_MIN) v = INPUT_TOUCH_MIN;
    if (v > INPUT_TOUCH_MAX) v = wrap ? INPUT_TOUCH_MIN : INPUT_TOUCH_MAX;
    inputdev_set_touch_speed(d->id, v);
    break;
  }
  case SET_SPEED:
    inputdev_set_mouse_speed(d->id, step(d->mouse_speed ? d->mouse_speed : INPUT_SPEED_DEFAULT, input_speed_steps, INPUT_SPEED_STEPS, dir, wrap));
    break;
  case SET_KBD: {
    static const int seq[] = {INPUT_KBD_UK, INPUT_KBD_US, INPUT_KBD_DE, INPUT_KBD_FR};
    inputdev_set_kbd_layout(d->id, step(inputdev_kbd_layout(d->id), seq, 4, dir, 1));
    break;
  }
  }
  struct input_device now;
  if (!inputdev_get(d->id, &now)) { // the stored values, as applied
    d->player = now.player; d->player_auto = now.player_auto; d->touch_speed = now.touch_speed;
    d->mouse_speed = now.mouse_speed; d->pad_layout = now.pad_layout; d->kbd_layout = now.kbd_layout;
  }
}
static const char *action_name(int n) {
  switch (setting_at(n)) {
  case SET_PLAYER: return "Player";
  case SET_LAYOUT: return "Button layout";
  case SET_TOUCH: return "Touchpad sensitivity";
  case SET_SPEED: return "Pointer speed";
  case SET_KBD: return "Keyboard layout";
  }
  if (selected.bluetooth) {
    if (n == 1)
      return "Forget device";
    return (selected.bt.connected || selected.bt.state)
               ? selected.bt.connected ? "Disconnect" : "Cancel connection"
           : selected.bt.paired ? "Reconnect"
           : selected.bt.failed ? "Try again" // it has never been connected: there is nothing to "re"-connect
                                : "Pair device";
  }
  if (selected.d.source == IDEV_VIRTUAL)
    return "Disconnect";
  return selected.d.connected ? "Disable input" : "Enable input";
}
static void choose_action(void) {
  int result;
  if (selected.bluetooth) {
    int op = opt_focus == 1 ? BT_DEVICE_FORGET
             : (selected.bt.connected || selected.bt.state)
                 ? BT_DEVICE_DISCONNECT
                 : BT_DEVICE_CONNECT;
    result = bt_device_action(selected.bt.addr, op);
  } else if (selected.d.source == IDEV_VIRTUAL)
    result = vinput_device_disconnect(selected.d.id);
  else
    result = usbhid_device_active(selected.d.id, !selected.d.connected);
  snprintf(note, sizeof note,
           result ? "The device is no longer available" : "Request accepted");
  su_pop();
  su_dirty();
}
static void opt_input(unsigned nav, int ch) {
  (void)ch;
  su_list_nav(nav, &opt_focus, action_count());
  if (nav & SU_BACK) {
    su_pop();
    return;
  }
  if (setting_at(opt_focus)) {
    // Left / Right change the focused setting; OK steps it on (and wraps)
    if (nav & (SU_LEFT | SU_RIGHT | SU_OK)) {
      change_setting(setting_at(opt_focus), nav & SU_LEFT ? -1 : 1, (nav & SU_OK) != 0);
      su_dirty();
    }
    return;
  }
  if (nav & SU_OK) {
    if (selected.bluetooth && !selected.bt.supported && opt_focus == 0 &&
        !selected.bt.connected) {
      snprintf(note, sizeof note,
               "This Bluetooth input type is not supported yet");
      su_pop();
      return;
    }
    if (selected.bluetooth &&
        (opt_focus == 1 || (!selected.bt.paired && !selected.bt.connected &&
                            !selected.bt.state))) {
      confirm_focus = 0;
      su_push(&confirmation);
    } else
      choose_action();
  }
}
static void opt_draw(struct surf *s, long t) {
  (void)t;
  su_header(s, "DEVICES", selected.d.name);
  int y = SU_TOP;
  if (selected.d.id) {
    char text[80];
    if (selected.d.vid || selected.d.pid)
      snprintf(text, sizeof text, "Device ID %u  \xB7  VID %04X  \xB7  PID %04X",
               selected.d.id, (unsigned)selected.d.vid, (unsigned)selected.d.pid);
    else
      snprintf(text, sizeof text, "Device ID %u", selected.d.id);
    y = su_para(s, &sysui_f_small, SU_MX, y, SU_PW - 2 * SU_MX, 24, text,
                SU_MIST) +
        24;
  }
  if (selected.bluetooth && selected.bt.failed && !selected.bt.connected && !selected.bt.state) {
    // why the last attempt failed, above what can be done about it
    static const char *const stage[] = {"", "connecting", "authenticating", "pairing", "setting up", "waiting", "starting"};
    char why[160], raw[64];
    su_bt_fail_text(selected.bt.fail_stage, selected.bt.fail_code, why, sizeof why);
    y = su_para(s, &sysui_f_body, SU_MX, y, SU_PW - 2 * SU_MX, 30, "Couldn't connect", SU_ERROR) + 6;
    y = su_para(s, &sysui_f_small, SU_MX, y, SU_PW - 2 * SU_MX, 24, why, SU_WHITE) + 6;
    if (selected.bt.fail_code)
      snprintf(raw, sizeof raw, "Bluetooth error 0x%02X while %s", selected.bt.fail_code,
               selected.bt.fail_stage < 7 ? stage[selected.bt.fail_stage] : "connecting");
    else
      snprintf(raw, sizeof raw, "No error code (%s)", selected.bt.fail_stage < 7 ? stage[selected.bt.fail_stage] : "connecting");
    y = su_para(s, &sysui_f_small, SU_MX, y, SU_PW - 2 * SU_MX, 24, raw, SU_MIST) + 22;
  }
  for (int i = 0; i < action_count(); i++) {
    char value[40];
    const char *v = setting_value(i, value, sizeof value);
    int player = setting_at(i) == SET_PLAYER;
    y = su_row(s, y, action_name(i), player ? 0 : v, opt_focus == i, 0);
    if (player) {
      int cy = y - SU_ROW_GAP - SU_ROW_H / 2, right = SU_PW - SU_MX - 24;
      player_badge(s, right, cy, selected.d.player, opt_focus == i ? SU_SLATE : SU_GRAPHITE);
      right -= PLAYER_BADGE_W + 12;
      su_text(s, &sysui_f_body, right - su_text_w(&sysui_f_body, v), cy - sysui_f_body.line / 2, v, SU_MIST, right);
    }
  }
  su_hints(s, nsettings ? "[A|Enter] Select [<>|<>] Change [B|Esc] Back" : "[A|Enter] Select [B|Esc] Back");
}
static void confirm_input(unsigned nav, int ch) {
  (void)ch;
  su_list_nav(nav, &confirm_focus, 2);
  if (nav & SU_BACK) {
    su_pop();
    return;
  }
  if (nav & SU_OK) {
    su_pop();
    if (confirm_focus == 1)
      choose_action();
  }
}
static void confirm_draw(struct surf *s, long t) {
  (void)t;
  su_header(s, "BLUETOOTH", action_name(opt_focus));
  int y = su_para(s, &sysui_f_body, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 32,
                  selected.d.name, SU_WHITE) +
          28;
  y = su_row(s, y, "Cancel", 0, confirm_focus == 0, 0);
  su_row(s, y, "Confirm", 0, confirm_focus == 1, 0);
  su_hints(s, "[A|Enter] Select [B|Esc] Back");
}
static const struct su_page options = {
    "Device actions", 0, opt_input, opt_draw, 0, 0, 0};
static const struct su_page confirmation = {
    "Confirm device action", 0, confirm_input, confirm_draw, 0, 0, 0};
