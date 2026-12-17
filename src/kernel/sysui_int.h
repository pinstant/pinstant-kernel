// sysui_int.h - what the mini-dash's pages share (sysui.c, sysui_wifi.c,
// sysui_osk.c). Not a public API. Agent G.
#ifndef SYSUI_INT_H
#define SYSUI_INT_H

#include "sysui.h"
#include "sysui_draw.h"

// Panel geometry (pixels on a 1080p screen; the panel is full height).
#define SU_PW      640          // panel width
#define SU_MX      40           // side margin
#define SU_ROW_H   72           // list row height
#define SU_ROW_GAP 12
#define SU_ROW_R   16           // row corner radius
#define SU_TOP     150          // first content line, under the header

// Navigation input for a page: edges with auto-repeat on the directions,
// plus one typed character (physical keyboard) or 0.
enum { SU_UP = 1, SU_DOWN = 2, SU_LEFT = 4, SU_RIGHT = 8, SU_OK = 16, SU_BACK = 32, SU_ALT = 64,
       SU_TAB_PREV = 128, SU_TAB_NEXT = 256,
       SU_NORTH = 512 };                     // pad Y / keyboard I: the Dashboard shortcut
enum { SU_CH_BS = 8, SU_CH_ENTER = 13 };

struct su_page {
    const char *title;
    void (*enter)(void);                     // pushed (not when returned to)
    void (*input)(unsigned nav, int ch);
    void (*draw)(struct surf *s, long t);
    unsigned (*sig)(void);                   // changes -> redraw (0 = static)
    int  (*animating)(void);                 // redraw every 100 ms while 1
    int  takes_text;                         // physical typing goes to input()
};

extern const struct su_page su_page_home, su_page_wifi, su_page_country, su_page_text, su_page_netopt;
extern const struct su_page su_page_quit, su_page_power;   // sysui_power.c
extern int su_quit_hold_note;            // the Quit page says why it opened (Home held on a game that can't leave)
extern const struct su_page su_page_engset;                // sysui_engset.c: the engine's settings

void su_push(const struct su_page *p);
void su_pop(void);                           // the last pop closes the panel
void su_dirty(void);
void su_action(int act);                     // SYSUI_ACT_QUIT / _SUSPEND / _CLOSED
const char *su_title(void);                  // running program ("" none)
unsigned su_caps(void);

// Shared pieces (sysui.c).
void su_header(struct surf *s, const char *eyebrow, const char *title);
// List row: label left, value right (or 0), chevron if `more`. Returns y below.
int  su_row(struct surf *s, int y, const char *label, const char *value, int focused, int more);
// Button hints (sysui_glyph.c): the dashboard's key caps and pad glyphs for the
// input used last. A row is "[pad|keys] Label [pad|keys] Label": pad = A B X Y
// (south / east / west / north face button), LR (both bumpers), LB, RB, VIEW,
// or a key-cap text; keys = key caps separated by spaces; "<>" = the arrows.
// An empty side leaves that hint out for that device.
void su_hints(struct surf *s, const char *hints);            // the page's hint bar
int  su_hint_row(struct surf *s, int x, int cy, int xmax, const char *hints);   // returns the end x
int  su_hint_bumper(struct surf *s, int x, int cy, int right);                  // returns its width
// Which input the hints follow (sysui_sys.c polls; pure, host-tested).
// Only a deliberate use counts, and only its start: a key or button going
// down, or the stick being pushed. A held key, a held stick, a stick that
// trembles near the threshold, mouse and touchpad movement change nothing,
// so the hint bar cannot flicker between the two sets.
struct su_follow { int pad, kb_was, pad_was; };
int  su_follow_input(struct su_follow *f, int kb_any, int pad_any);              // returns 1 = pad, 0 = keyboard
// A stick counts as pushed past SU_STICK_ON and stays so until it is back
// under SU_STICK_OFF (the dashboard's 20000, plus a way back down).
#define SU_STICK_ON  20000
#define SU_STICK_OFF 12000
int  su_stick_pushed(int *held, int lx, int ly);
// A contiguous group of data rows is a single spatial focus target.
// Ordinary menu buttons still use su_list_nav directly.
struct su_list { int active, selected; };
int su_list_input(struct su_list *list, unsigned nav, int *focus, int first, int count, int total);
void su_list_outline(struct surf *s, int y, int rows);
void su_list_nav(unsigned nav, int *focus, int n);

void su_devices_enter(void);
void su_devices_input(unsigned nav);
int su_devices_at_top(void);
const char *su_devices_hints(void);
void su_devices_draw(struct surf *s,int y,int bottom,long t,int active);
int  su_devices_animating(void);                // a Bluetooth scan is running: its spinner turns
// Why a Bluetooth attempt failed, in plain words (stage BT_FAIL_*, the stack's code).
void su_bt_fail_text(int stage, int code, char *out, int n);
unsigned su_devices_sig(void);

// Settings tab (sysui_settings.c): OS settings for every game and app. Each
// is a choice ("A|B|C", the contextual tabs' format); set() applies at once.
struct su_setting {
    const char *label, *choices;
    int  (*get)(void);                       // the selected index
    void (*set)(int index);
    const struct su_page *page;              // instead of choices: A opens this page; get() picks the value from `choices`
};
int su_settings_count(void);
const struct su_setting *su_settings_at(int i);
unsigned su_settings_sig(void);

// Text entry page (sysui_osk.c): open with a prompt and a completion.
// done(text) runs when the user confirms; the page pops itself.
void su_text_open(const char *title, const char *prompt, int secret, int maxlen,
                  void (*done)(const char *text));

void su_text_abort(void);
void su_text_open_native(const char *, const char *, const char *, int, int, int,
                         void (*done)(const char *, int));

// Now Playing card (sysui_media.c, agent D): the OS media session's player,
// docked at the bottom of Home. Focus stops: the position bar (when the player
// can seek), then the controls.
int su_saver_card(struct surf *s, long now, int force);
int  su_media_refresh(long now, int force);  // 1 = redraw (serial changed, or the position moved)
int  su_media_present(void);
int  su_media_editing(void);
int  su_media_height(void);                   // 0 = no card
int  su_media_stops(void);                    // 0..2
unsigned su_media_input(int stop, unsigned nav, long now);   // returns the nav it didn't use
void su_media_draw(struct surf *s, int y, int focus_stop, long t);   // focus_stop -1 = none
int  su_media_animating(void);
const char *su_media_hints(int stop);

#endif
