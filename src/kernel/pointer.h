// pointer.h - the OS mouse pointer (docs/pointer.md): opt-in per program,
// drawn by the OS as its own HVS plane (the glass pointer, glassptr.c), so it
// costs the app no drawing. Follows the mouse in 1920x1080 screen space; hides
// after 5 s without movement and on pad / keyboard input (configurable);
// comes back when the mouse moves. GPL-2.0-or-later (this project).
#ifndef POINTER_H
#define POINTER_H

#include <stdint.h>

// ---- ABI proposal (entries 112..115, docs/pointer-abi.patch) ----
#ifndef PIN_POINTER_ON
#define PIN_POINTER_OFF 0
#define PIN_POINTER_ON  1
#define PIN_POINTER_HIDE_ON_PAD (1u << 0)   /* default on */
#define PIN_POINTER_HIDE_ON_KEY (1u << 1)   /* default on */
#define PIN_POINTER_NO_JELLY    (1u << 2)   /* no bend */
#define PIN_POINTER_PLAIN       (1u << 3)   /* frosted only: no refraction (cheapest) */
struct pin_pointer_state {
    int32_t  x, y;            /* hotspot, 1920x1080 screen space */
    uint32_t buttons;         /* bit 0 left, 1 right, 2 middle */
    uint32_t visible;         /* drawn now (0 while auto-hidden) */
    uint32_t _pad[4];         /* 32 bytes */
};
struct pin_pointer_config {
    uint32_t size;            /* sizeof(struct pin_pointer_config) */
    uint32_t flags;           /* PIN_POINTER_HIDE_* | NO_JELLY | PLAIN */
    uint32_t idle_hide_ms;    /* hide after this long without movement; 0 = never (default 5000) */
    uint32_t speed_pct;       /* mouse counts -> pixels, percent (default 100) */
    uint32_t height_px;       /* arrow height, 0 = default (58 at 1080p) */
    uint32_t _pad[3];         /* 32 bytes */
};
#endif

struct prog;
// Kernel side
// Physical touch mouse contact, including reports with a fractional/zero delta.
void pointer_touch_contact(int slot, int active);
void pointer_mouse(int type, int code, int value, int value2);   // every mouse event (vinput.c)
void pointer_present(struct prog *p);    // show_planes (bgsched_present): render for this frame
void pointer_tick(struct prog *front);   // pause points (vinput_frame): input-driven hiding; redraw if nobody presents
void pointer_owner_gone(struct prog *p); // its program ended
// The OS keyboard (osk_ov.c): 1 = the pointer is on screen now, at (*x, *y).
int  pointer_visible_at(int *x, int *y);
// stats for /v1/perf (render cost)
int  pointer_perf_json(char *b, int n);
// Remote tools (pinctl pointer): turn it on for whoever presents next (a
// test before apps use the ABI), or off.
void pointer_remote(int on);

// ABI (any program; the pointer belongs to whoever turned it on, and shows
// only while that program is on screen)
int  pointer_abi_show(uint32_t on);
int  pointer_abi_set_pos(int32_t x, int32_t y);
int  pointer_abi_get(struct pin_pointer_state *out);
int  pointer_abi_config(const struct pin_pointer_config *c);

#endif
