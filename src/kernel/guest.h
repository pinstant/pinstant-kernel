// guest.h - modal apps and microapps (docs/modal-apps.md): small apps that
// run OVER the dashboard or the mini-dash instead of replacing them.
//
//  - Modal app: "type": "app", "presentation": "modal" (or "micro", which is
//    also launchable from the dashboard). The dashboard's app_launch() runs
//    it nested in the dashboard's own call, in SLOT_SAVER (224 MB): the
//    dashboard is frozen, never unloaded, and its last frame stays on the
//    main HVS plane under a dim scrim. The app's committed plane is shown as
//    a window (its source size, centred unless it gives dst_x/dst_y, with
//    per-pixel alpha for ARGB8888) on the guest layer. Quit (sys_exit, or
//    Home) takes the window off at the next vblank BEFORE the teardown.
//  - Microapp: "presentation": "micro". Listed in the mini-dash (sysui.c);
//    opening one runs it nested in the mini-dash's loop, in SLOT_MICRO
//    (32 MB). The game under the mini-dash stays paused the whole time, so a
//    microapp never costs a running game anything. Its window goes above
//    the mini-dash panel. Home closes it (back to the mini-dash).
//  - Both read the dashboard's theme (guest_theme_get) and may set a badge
//    on their mini-dash tile (guest_badge_set) that outlives the app.
// GPL-2.0-or-later (this project).
#ifndef GUEST_H
#define GUEST_H

#include <stdint.h>
#include <stddef.h>

// ---- pure part (no kernel calls; test/guest_host drives it) -------------

enum { GUEST_FULL = 0, GUEST_MODAL = 1, GUEST_MICRO = 2 };
// Manifest "presentation" of a type-3 (app) entry -> GUEST_*; anything but
// an app, or an unknown value, is GUEST_FULL (replaces the dashboard).
int guest_presentation(int type, const char *presentation);

// Theme (proposed ABI struct pin_theme, docs/modal-apps-abi.patch). Colours
// are 0xAARRGGBB, alpha 0xFF except the scrim.
#define GUEST_THEME_DARK  0
#define GUEST_THEME_LIGHT 1
enum {
    GTC_BG = 0,        // window background
    GTC_SURFACE,       // cards, fields, list rows
    GTC_RAISED,        // buttons, the focused row's fill
    GTC_LINE,          // dividers, outlines
    GTC_TEXT,
    GTC_TEXT_DIM,
    GTC_ACCENT,        // primary buttons, selection
    GTC_ACCENT_HI,     // focus ring, highlights
    GTC_ACCENT_LO,     // pressed
    GTC_ON_ACCENT,     // text on GTC_ACCENT
    GTC_SUCCESS,
    GTC_WARNING,
    GTC_ERROR,
    GTC_INFO,
    GTC_SCRIM,         // behind a modal window (alpha = strength)
    GTC_FOCUS_GAP,     // the gap between a control and its focus ring
    GTC_COUNT = 16
};
#define GUEST_THEME_REDUCE_MOTION 1u
#define GUEST_THEME_GLASS         2u   // Settings > Theme > Glass is on (glass_blur says how blurred)
// The OS draws glass under this program's window (a modal app / microapp:
// a blurred, dimmed copy of what is behind it, or the mini-dash's own glass
// in a tab): draw the window's background transparent (pinui's
// pui_window_frame does). Per program: the manifest's "window_glass": false
// turns it off. docs/modal-apps.md "Window glass".
#define GUEST_THEME_WINDOW_GLASS  4u
// Glass blur is on the dashboard's blur scale since 7.2 (its ui.c BLUR_MAX):
// 0..30, where 30 is "100%" on the slider and the old scale's 30 % (the
// sg_blur strength, 0..100, is the same number). Older files stored 0..100
// in tens: those are mapped as the dashboard's blur_migrate does.
#define GUEST_THEME_GLASS_BLUR_MAX 30
#define GUEST_THEME_GLASS_BLUR_DEFAULT 30
#define GUEST_THEME_GLASS_DIM_DEFAULT 75   // "glass_dim" 50..100 in fives (dark theme): 75 = the look before it
struct guest_theme {               // == struct pin_theme (proposal), 128 bytes
    uint32_t size;
    uint32_t mode;                 // GUEST_THEME_DARK / _LIGHT
    uint32_t color[GTC_COUNT];
    uint32_t radius;               // corner radius, px at 1920x1080
    uint32_t focus_ring;           // focus ring width, px
    uint32_t text_scale;           // percent (100 = the design sizes)
    uint32_t flags;                // GUEST_THEME_REDUCE_MOTION, GUEST_THEME_GLASS
    char     font[32];             // family name: "Plus Jakarta Sans"
    uint32_t glass_blur;           // 7.2: Glass blur 0..30 (theme.json "glass_blur", GUEST_THEME_GLASS_BLUR_MAX); 0 or no GLASS flag = no blur.
                                   // Was reserved (zero): older kernels give 0, as do older callers expect.
    uint32_t glass_dim;            // 7.2: Glass dim 50..100 (theme.json "glass_dim", dark theme); 0 = an older kernel (= 75)
};
#define GUEST_ACCENT_DEFAULT 0xA32258u      // Raspberry core (src/ui/ui_tokens.h)
// Palette for a mode and accent (0xRRGGBB).
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t);
// theme.json (Settings > Theme, agent D; shape in docs/modal-apps.md) ->
// theme. A missing/invalid file or field keeps the default (dark, Raspberry).
int guest_blur_pct(const struct guest_theme *t);
void guest_theme_from_json(const char *js, size_t n, struct guest_theme *t);

// Where a guest window goes on a sw x sh screen: dst_w/dst_h 0 = centred,
// else at (dst_x, dst_y); always clamped fully on screen. 0, or -1 if the
// window is bigger than the screen.
int guest_place(unsigned sw, unsigned sh, unsigned w, unsigned h, int dst_x, int dst_y,
                unsigned dst_w, unsigned dst_h, int *x, int *y);

// Badges on mini-dash tiles: a small table keyed by app id.
#define GUEST_BADGES 16
struct guest_badge { char id[65]; uint32_t count; char text[40]; };
// Set (count or text non-empty) or clear the badge of id. 0, or -1 if full.
int guest_badge_put(struct guest_badge *tab, int n, const char *id, uint32_t count, const char *text);
const struct guest_badge *guest_badge_find(const struct guest_badge *tab, int n, const char *id);

// Mini-dash list shape is also used by the host UI harness.
struct guest_micro_info {
    char id[65]; char title[64]; uint32_t badge; char badge_text[40];
    // its mini-dash tab (docs/minidash-tabs.md; game_info_t mtab_*): tab_id "" = none
    char tab_id[24]; char tab_title[24]; char tab_icon[16]; int tab_compact, hide_from_apps;
};
int guest_micro_list(struct guest_micro_info *out, int max);
int guest_micro_open(const char *id, const unsigned char hid[8]);

// ---- a microapp in its mini-dash tab (docs/minidash-tabs.md) ----------------
// The tab body, in screen pixels; compact = the app lays itself out in it.
struct guest_tab { char id[24]; int x, y; unsigned w, h; int compact; };
// request_quit flag: "I'm at my root, give the tab strip the input back"
// (pin_micro_tab_unfocus). The app stays loaded, paused, its window shown.
#define GUEST_REQUEST_TAB_UNFOCUS (1u << 8)
// request_quit flag: "open me full" (pin_micro_tab_open_full): the tab app
// quits and opens again over the mini-dash as a plain microapp.
#define GUEST_REQUEST_TAB_FULL    (1u << 9)
#define GUEST_REQUEST_TAB_PLAYER  (1u << 10)
// Where a w x h window goes in the body: smaller ones centred (letterboxed),
// bigger ones show their middle (cropped). *x, *y on screen; the shown part
// of the window is (*cx, *cy) .. + (*cw, *ch). -1 if nothing fits.
int guest_tab_place(const struct guest_tab *t, unsigned w, unsigned h, int *x, int *y,
                    unsigned *cx, unsigned *cy, unsigned *cw, unsigned *ch);
// The launch args of a tab app (its argv[1]): "tab=<id> w=<w> h=<h>".
int guest_tab_args(char *out, size_t n, const struct guest_tab *t);

// ---- kernel part ---------------------------------------------------------
#ifndef GUEST_HOST
struct prog;
struct pin_plane;

// abi.c show_planes(): if p is the running modal app / microapp, show its
// plane as the guest window (px = first pixel, pl = plane; px 0 = nothing)
// and return 1; 0 for everyone else (normal full-screen path).
int  guest_present(struct prog *p, const void *px, const struct pin_plane *pl, unsigned sw, unsigned sh);
int  guest_owns_window(struct prog *p);
// loader_run_prog(): p ended; take its window off now (before the teardown).
void guest_hide(struct prog *p);
// Home: close the running modal app / microapp (window off at once, then a
// QUIT_REQUEST with a short grace). 1 if it did.
int  guest_home(void);
int  guest_micro_running(void);
// Every pause point of every program (via scrsave_frame): Wi-Fi service for guests.
void guest_frame(struct prog *p);
// Cooperative foreground pair. Only a guest opened by a live mini-dash
// yields its loop to its parent. Standalone launches remain synchronous.
int guest_panel_pending(void);
void guest_panel_yield(struct prog *p);
int guest_panel_resume(void);
void guest_panel_close(void);

// abi.c a_app_launch(): app gi wants to run over the dashboard?
int  guest_is_modal(int gi);
// Run app gi as a modal over the shell (nested; returns when it ended).
int  guest_modal_launch(struct prog *shell, int gi, const char *args);

// For the mini-dash (sysui.c, agent G):
// Open microapp id over the mini-dash (nested; returns its exit code when it
// is closed). hid = the keyboard report held now (that key is not delivered
// as a press), or 0. The caller redraws its panel afterwards.
// Same, with argv[1] = "open=<arg>" (a toast's deep link), arg may be NULL.
int  guest_micro_open_arg(const char *id, const unsigned char hid[8], const char *arg);
// Open microapp id in its tab (nested, as guest_micro_open_arg). While it
// runs, LB / RB are the OS's: they park it (paused at its pause point, the
// mini-dash runs there) and change tab. Back to its tab: guest_tab_focus.
int  guest_micro_open_tab(const char *id, const unsigned char hid[8], const struct guest_tab *t);
struct prog *guest_tab_owner(void);     // the program underneath the embedded browser
int  guest_tab_parked(void);             // a tab app is parked: the mini-dash has the input
const char *guest_tab_app(void);         // the tab app running (parked or not), "" = none
void guest_tab_focus(int from_above);              // the parked app gets the input back (window on)
void guest_tab_show(int on);             // parked: its window on (its tab is open) or off
void guest_tab_quit(void);               // the tab app quits (window off at once); no-op without one
int  guest_tab_close_after(void);        // Home closed the tab app: close the mini-dash too (read and clear)
// abi.c's input route: the pad buttons the OS takes from p now (LB / RB
// while a tab app has the input), and the presses it took.
uint32_t guest_tab_steal(struct prog *p);
void guest_tab_stolen(struct prog *p, uint32_t pressed);
// loader_app_request_quit with GUEST_REQUEST_TAB_UNFOCUS: 0, or PIN_E_INVAL (not a tab app).
int  guest_tab_unfocus(struct prog *p);
int  guest_tab_player(struct prog *p);
int  guest_tab_browsing(struct prog *p);
// ... with GUEST_REQUEST_TAB_FULL: 0, or PIN_E_INVAL (not a tab app).
int  guest_tab_full(struct prog *p);
int  guest_tab_full_after(void);         // the app asked to open full (read and clear)
// The ABI table guests get: the full one plus the rc8 entries (theme_get,
// micro_badge, micro_notify_at, toast) until E's table has them.
const void *guest_get_abi(uint32_t major, uint32_t min_size);

// Proposed ABI entries (docs/modal-apps-abi.patch) - the table wiring is E's.
int  guest_abi_theme_get(struct guest_theme *t);
// Invalidate the cached system theme on an atomic config mutation (no I/O).
void guest_theme_path_changed(const char *path);
int  guest_abi_micro_badge(uint32_t count, const char *text);
// Raise this app's badge (count + 1, text) at when_us (the app's time_us
// clock); one per app, a new call replaces it, 0 cancels.
int  guest_abi_micro_notify_at(uint64_t when_us, const char *text);
#endif

#endif
