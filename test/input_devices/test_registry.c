#include "gamepad.h"
#include "inputdev.h"
#include "inputhint.h"
#include <stdio.h>
#include <string.h>
// The hint glyph a confirm press shows (pin_hints.c), through a backend that
// only records the letter: hints and behaviour must name the same button.
static char hint_txt[16];
static void h_rr(void *u, float x, float y, float w, float h, float r, uint32_t c) { (void)u; (void)x; (void)y; (void)w; (void)h; (void)r; (void)c; }
static void h_ring(void *u, float x, float y, float w, float h, float r, float t, uint32_t c) { (void)u; (void)x; (void)y; (void)w; (void)h; (void)r; (void)t; (void)c; }
static float h_text(void *u, int f, float x, float y, uint32_t c, const char *s) { (void)u; (void)f; (void)x; (void)y; (void)c; snprintf(hint_txt, sizeof hint_txt, "%s", s); return 10; }
static float h_tw(void *u, int f, const char *s) { (void)u; (void)f; (void)s; return 10; }
static float h_line(void *u, int f) { (void)u; (void)f; return 20; }
static const char *confirm_glyph(void) {
  struct pin_input_hint h; struct pin_hints_ctx cx;
  struct pin_hints_draw d = {0, h_rr, h_ring, h_text, h_tw, h_line};
  inputhint_get(&h); pin_hints_ctx_init(&cx, &h, 0); hint_txt[0] = 0;
  pin_hints_glyph(&d, &cx, 0, 0, PIN_HINT_CONFIRM, 0, 1);
  return hint_txt;
}
#include <assert.h>
#include <stdio.h>
#include <string.h>
void input_note_physical(void) {}
int main(void) {
  int16_t axis[6] = {0};
  struct input_player_state p;
  struct input_device d;
  int slots[8];
  uint32_t ids[8];
  for (int i = 0; i < 8; i++) {
    slots[i] = gamepad_attach_virtual(PAD_KIND_PS4, i);
    assert(slots[i] == i);
    char key[32];
    snprintf(key, sizeof key, "controller:%d", i);
    ids[i] = inputdev_pad_bind(i, key, IDEV_VIRTUAL, 1, 2, key);
    assert(ids[i]);
  }
  assert(gamepad_count() == 8 && gamepad_attach_virtual(PAD_KIND_PS4, -1) < 0);
  for (int i = 0; i < 8; i++) {
    axis[0] = 1000 + i;
    assert(!gamepad_set_state(i, 1u << i, axis));
    assert(!inputdev_player(i, &p));
    assert(p.buttons == (1u << i) && p.axis[0] == 1000 + i && p.flags == 1 &&
           p.devices == 1);
  }
  uint32_t k = inputdev_connect("usb:keyboard", IDEV_KEYBOARD, IDEV_USB, 0, 1,
                                2, "Keyboard", 1);
  uint32_t m =
      inputdev_connect("usb:mouse", IDEV_MOUSE, IDEV_USB, 0, 1, 3, "Mouse", 1);
  assert(!inputdev_assign(k, 8) && !inputdev_assign(m, 8));
  // The two interfaces of one receiver share a label but retain independent
  // player assignments and settings even if the label changes.
  assert(!inputdev_set_kbd_layout(k, INPUT_KBD_FR));
  uint32_t saved = inputdev_settings_generation();
  inputdev_set_name(k, "Logitech USB Receiver");
  inputdev_set_name(m, "Logitech USB Receiver");
  assert(!inputdev_get(m, &d) && d.kind == IDEV_MOUSE && !strcmp(d.name, "Logitech USB Receiver"));
  inputdev_disconnect(k);
  assert(inputdev_connect("usb:keyboard", IDEV_KEYBOARD, IDEV_USB, 0, 1, 2, "Keyboard", 1) == k);
  inputdev_set_name(k, "Receiver 2");
  inputdev_set_name(k, "");
  assert(!inputdev_get(k, &d) && d.kind == IDEV_KEYBOARD && !strcmp(d.name, "Receiver 2"));
  assert(d.player == 8 && !d.player_auto && d.kbd_layout == INPUT_KBD_FR);
  assert(inputdev_settings_generation() == saved);
  uint8_t report[8] = {0, 0, 4};
  inputdev_keyboard(k, report);
  inputdev_mouse(m, 20, -30, 2, 1);
  assert(!inputdev_player(7, &p));
  assert(p.devices == 3 && p.flags == 7 && (p.keys[0] & (1u << 4)) &&
         p.mouse_x == 20 && p.mouse_y == -30 && p.mouse_wheel == 2 &&
         p.mouse_buttons == 1);
  assert(!inputdev_assign(ids[0], 8));
  assert(inputdev_pad_id(0) == ids[0]);
  assert(!inputdev_player(7, &p));
  assert(!(p.buttons & 1) && p.devices == 4);
  gamepad_set_state(0, 0, axis);
  gamepad_set_state(0, 1, axis);
  assert(!inputdev_player(7, &p) && (p.buttons & 1));
  assert(!inputdev_player(0, &p));
  assert(!(p.buttons & 1));
  // Keyboard/mouse can leave together; cumulative mouse counters never jump.
  assert(!inputdev_assign(m, 2));
  inputdev_mouse(m, 7, 0, 0, 0);
  assert(!inputdev_player(7, &p) && p.mouse_x == 20);
  assert(!inputdev_player(1, &p) && p.mouse_x == 7);
  memset(report, 0, sizeof report);
  inputdev_keyboard(k, report);
  assert(!inputdev_player(7, &p) && !(p.keys[0] & (1u << 4)));
  // A tap between two frames survives one snapshot, then releases.
  report[2] = 5;
  inputdev_keyboard(k, report);
  report[2] = 0;
  inputdev_keyboard(k, report);
  assert(!inputdev_player(7, &p) && (p.keys[0] & (1u << 5)));
  assert(!inputdev_player(7, &p) && !(p.keys[0] & (1u << 5)));
  gamepad_detach(0);
  assert(!inputdev_get(ids[0], &d) && !d.connected);
  assert(gamepad_attach_virtual(PAD_KIND_PS4, 0) == 0);
  assert(inputdev_pad_bind(0, "controller:0", IDEV_VIRTUAL, 1, 2,
                           "Controller") == ids[0]);
  assert(inputdev_pad_player(0) == 8);
  assert(!inputdev_enable(k, 0));
  assert(!inputdev_player(7, &p) && !(p.flags & 2));
  assert(!inputdev_enable(k, 1));
  // Opening/closing overlays blocks held menu inputs until a physical release.
  report[2] = 6;
  inputdev_keyboard(k, report);
  inputdev_clear_taps();
  assert(!inputdev_player(7, &p) && !(p.keys[0] & (1u << 6)));
  inputdev_keyboard(k, report);
  inputdev_clear_taps();
  assert(!inputdev_player(7, &p) && !(p.keys[0] & (1u << 6)));
  report[2] = 0;
  inputdev_keyboard(k, report);
  report[2] = 6;
  inputdev_keyboard(k, report);
  assert(!inputdev_player(7, &p) && (p.keys[0] & (1u << 6)));
  for (int i = 1; i <= 8; i++) {
    uint8_t rgb[3], old[3];
    inputdev_player_colour(i, rgb);
    assert(rgb[0] || rgb[1] || rgb[2]);
    for (int j = 1; j < i; j++) {
      inputdev_player_colour(j, old);
      assert(memcmp(rgb, old, 3));
    }
  }
  assert(inputdev_assign(k, 0) < 0 && inputdev_assign(k, 9) < 0 &&
         inputdev_player(8, &p) < 0);
  // Button layout: a Switch pad is Nintendo by default (its A, on the right, is A);
  // set to Xbox, the right button is B again. Apps and players see the swap.
  for (int i = 0; i < PAD_MAX; i++)
    gamepad_detach(i);
  int sw = gamepad_attach_src(PAD_KIND_SWITCH, 0x057e, 0x2009, 0, 0, PAD_SRC_BLUETOOTH);
  uint8_t rep[12] = {0x30, 0, 0, 0x08}; // Nintendo A (the east button)
  struct pad_state ps;
  assert(sw >= 0);
  gamepad_report(sw, rep, sizeof rep);
  assert(!gamepad_state(sw, &ps) && (ps.buttons & (1u << PAD_A)) && !(ps.buttons & (1u << PAD_B)) && gamepad_swapped(sw));
  // HNT1 says so too, and the confirm hint is the A on the right (the project owner, 12-12)
  {
    struct pin_input_hint h;
    inputhint_get(&h);
    assert(h.device == PIN_HINT_DEV_PAD && h.family == PIN_HINT_FAMILY_NINTENDO && (h.flags & PIN_HINT_F_SWAPPED));
    assert(!strcmp(confirm_glyph(), "A"));
  }
  rep[3] = 0;
  gamepad_report(sw, rep, sizeof rep);
  assert(!inputdev_set_button_layout(inputdev_pad_id(sw), INPUT_LAYOUT_XBOX));
  rep[3] = 0x08;
  gamepad_report(sw, rep, sizeof rep);
  assert(!gamepad_state(sw, &ps) && (ps.buttons & (1u << PAD_B)) && !(ps.buttons & (1u << PAD_A)) && !gamepad_swapped(sw));
  rep[3] = 0x04; // on the Xbox layout confirm is the bottom button, labelled B: the hint says B
  gamepad_report(sw, rep, sizeof rep);
  assert(!gamepad_state(sw, &ps) && (ps.buttons & (1u << PAD_A)) && !strcmp(confirm_glyph(), "B"));
  puts("input registry: 8 real pad slots, per-player isolation, shared "
       "keyboard/mouse, reassignment, stable IDs, hotplug and tap/release "
       "passed");
}
