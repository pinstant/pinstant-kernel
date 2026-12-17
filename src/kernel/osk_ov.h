// osk_ov.h - the OS on-screen keyboard (docs/on-screen-keyboard.md): one
// keyboard for every program, a glass panel at the bottom of the screen on
// HVS overlay slot 9, over the program (which keeps running and draws its own
// field). While it is open and its program is in front, it takes the pads,
// typing on physical keyboards and pointer clicks on the panel.
// GPL-2.0-or-later.
#ifndef OSK_OV_H
#define OSK_OV_H
#include <stdint.h>
#include <stddef.h>
#include "pin_osk.h"

#define OSK_OV_SLOT    9               // hvs.c OV_OSK: over the program, guest windows and the mini-dash
#define OSK_PANEL_WMAX 1200
#define OSK_PANEL_HMAX 600
#define OSK_MARGIN_B   36              // from the bottom of the screen

// hvs.c build(): every display-list build (nothing open: one load).
void osk_ov_prepare(void);
// gamepad.c commit(): a pad's new state -> what apps see. While the keyboard
// is up everything but Guide is taken (axes zeroed); a button held when it
// closes stays away until released.
uint32_t osk_ov_pad(int slot, uint32_t buttons, int16_t *axes, int naxes);
// usbhid.c usbhid_poll(): the merged keyboard report about to be handed out.
// While the keyboard is up, keys going down are typed into it and taken out
// of the report (until released). Home and the OS's media / volume keys stay.
void osk_ov_kbd(unsigned char report[8]);
// vinput.c vinput_frame(): every pause point of the front program. Input,
// painting, and a display refresh when the program presents nothing.
void osk_ov_tick(const void *front);
// vinput.c: a mouse button event; 1 = it was on the panel (taken).
int  osk_ov_mouse_button(int code, int down);
// loader.c: program p ended (exit, crash, close): its keyboard goes.
void osk_ov_owner_gone(const void *p);

// abi.c (OSK1), after copying the caller's strings. owner = the program.
int  osk_ov_open(const void *owner, uint32_t kind, uint32_t flags, uint32_t max_len,
                 const char *title, const char *text, int32_t cursor);
int  osk_ov_poll(const void *owner, struct pin_osk_event *ev);   // 1 / 0 / PIN_E_*
int  osk_ov_close(const void *owner);
int  osk_ov_set_text(const void *owner, const char *text, int32_t cursor);
int  osk_ov_is_open(void);
const void *osk_abi_table(uint32_t min_size);   // abi.c; also handed out by guest_get_abi

// The Pi side (osk_ov.c, !HOST; host tests provide their own).
int  osk_owner_front(const void *owner);        // 1 = that program is on screen, nothing of the OS over it
int  osk_pointer_at(int *x, int *y);            // 1 = the OS pointer is visible there (screen space)
int  osk_text_layout(void);                     // INPUT_KBD_* of the keyboard typed on last (UK default)
uint64_t osk_now_us(void);
#endif
