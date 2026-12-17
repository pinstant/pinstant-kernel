// osk_core.h - the on-screen keyboard's state: the text being edited, the
// key grid for the layout / page / shift in use, focus movement and every
// command (pad, pointer, physical keyboard). Pure: no drawing, no kernel
// (host-tested: test/osk_host). docs/on-screen-keyboard.md.
// GPL-2.0-or-later.
#ifndef OSK_CORE_H
#define OSK_CORE_H
#include <stdint.h>
#include "pin_osk.h"

enum { OSK_PAGE_LETTERS = 0, OSK_PAGE_ACCENTS, OSK_PAGE_SYMBOLS, OSK_PAGES };
// What a key does.
enum { OSK_A_NONE = 0, OSK_A_CHAR, OSK_A_STR, OSK_A_SHIFT, OSK_A_PAGE, OSK_A_SPACE, OSK_A_BKSP,
       OSK_A_LEFT, OSK_A_RIGHT, OSK_A_DONE, OSK_A_ENTER, OSK_A_SHOW };
#define OSK_ROWS  5
#define OSK_RKEYS 14
#define OSK_GRID_W 24                    // the grid's width in half keys
struct osk_key { uint8_t act, x, w; uint16_t cp; const char *str; };   // x, w in half keys
struct osk_row { int n; struct osk_key k[OSK_RKEYS]; };
struct osk_grid { int nrows; struct osk_row r[OSK_ROWS]; };

// Commands.
enum { OSK_C_UP = 1, OSK_C_DOWN, OSK_C_LEFT, OSK_C_RIGHT, OSK_C_PRESS, OSK_C_BKSP, OSK_C_SPACE,
       OSK_C_SHIFT, OSK_C_CURL, OSK_C_CURR, OSK_C_PGPREV, OSK_C_PGNEXT, OSK_C_DONE, OSK_C_CANCEL,
       OSK_C_CAPS, OSK_C_SHOW };

struct osk_core {
    uint32_t kind, flags;
    int maxch, layout;                   // INPUT_KBD_* (inputdev.h); 0 = UK
    char text[PIN_OSK_TEXT_MAX];
    int len, cur;                        // bytes
    char init[PIN_OSK_TEXT_MAX];         // as opened (Cancel gives it back)
    char title[PIN_OSK_TITLE_MAX];
    int page, shift, show;               // shift: 0 off, 1 the next key, 2 caps lock
    int row, col;                        // the focused key
    int result;                          // 0 open; PIN_OSK_EV_DONE / _CANCEL / _KEYBOARD
    int edited;                          // text or cursor changed (the program has not seen it)
    int dirty;                           // the panel must be painted again
    struct osk_grid g;
};

// p's strings are not used (title / text are passed already copied).
void osk_core_open(struct osk_core *c, uint32_t kind, uint32_t flags, uint32_t max_len,
                   const char *title, const char *text, int32_t cursor, int layout);
void osk_core_cmd(struct osk_core *c, int cmd);
// A key going down on a physical keyboard (HID usage, modifier byte). 1 = it
// did something.
int  osk_core_key(struct osk_core *c, unsigned usage, unsigned mods);
int  osk_core_type(struct osk_core *c, unsigned cp);     // 1 = typed
void osk_core_set_text(struct osk_core *c, const char *t, int32_t cursor);
void osk_core_focus(struct osk_core *c, int row, int col);
void osk_core_layout(struct osk_core *c, int layout);    // the layout setting changed
void osk_core_wipe(struct osk_core *c);
// What a key shows (UTF-8 into out); the Done / page / shift labels follow the state.
void osk_key_label(const struct osk_core *c, const struct osk_key *k, char *out, int cap);
int  osk_chars(const char *s);                           // code points in s
// UTF-8: decode one code point at s (n = its bytes; bad bytes read as 1-byte U+FFFD), encode cp.
unsigned osk_utf8_dec(const char *s, int *n);
int  osk_utf8_enc(unsigned cp, char *out);               // bytes written (<= 3: the BMP)
#endif
