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
struct guest_theme {               // == struct pin_theme (proposal), 128 bytes
    uint32_t size;
    uint32_t mode;                 // GUEST_THEME_DARK / _LIGHT
    uint32_t color[GTC_COUNT];
    uint32_t radius;               // corner radius, px at 1920x1080
    uint32_t focus_ring;           // focus ring width, px
    uint32_t text_scale;           // percent (100 = the design sizes)
    uint32_t flags;                // GUEST_THEME_REDUCE_MOTION
    char     font[32];             // family name: "Plus Jakarta Sans"
    uint32_t _reserved[2];
};
#define GUEST_ACCENT_DEFAULT 0xA32258u      // Raspberry core (src/ui/ui_tokens.h)
// Palette for a mode and accent (0xRRGGBB).
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t);
// theme.json (Settings > Theme, agent D; shape in docs/modal-apps.md) ->
// theme. A missing/invalid file or field keeps the default (dark, Raspberry).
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
struct guest_micro_info { char id[65]; char title[64]; uint32_t badge; char badge_text[40]; };
int guest_micro_list(struct guest_micro_info *out, int max);
int guest_micro_open(const char *id, const unsigned char hid[8]);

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
