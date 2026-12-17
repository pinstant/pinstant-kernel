// sysui.h - the mini-dash: the kernel-owned system overlay that Home opens
// over any game, shell or dashboard (PLATFORM_PLAN.md 6c,
// docs/wifi-design.md 7). An opaque side panel on its own HVS plane, drawn by
// the CPU only when something changes; the program underneath is paused by
// the loader while it is open. Pages: Home (resume, Wi-Fi, suspend, quit) and
// Wi-Fi (status, networks, country, password entry with an on-screen
// keyboard). GPL-2.0-or-later (this project). Agent G.
#ifndef SYSUI_H
#define SYSUI_H

#include <stdint.h>
// Persistent system-card recovery notice, independently testable rendering.
const uint32_t *sysui_card_notice_panel(int state, int *w, int *h);

// Pages a caller can open directly (sys_open_page; PIN_SYSPAGE_* in the ABI).
enum { SYSUI_PAGE_HOME = 0, SYSUI_PAGE_WIFI = 1,
       SYSUI_PAGE_GAME = 2, SYSUI_PAGE_APPS = 3, SYSUI_PAGE_STATUS = 4, SYSUI_PAGE_DEVICES = 5,
       SYSUI_PAGE_SETTINGS = 6 };              // kernel-internal (debug navigation); sys_open_page takes 0 and 1 only

// What the program underneath allows (sysui_open's caps).
enum { SYSUI_CAN_QUIT = 1, SYSUI_CAN_SUSPEND = 2, SYSUI_CAN_DASHBOARD = 4,
       SYSUI_CAN_ENGSET = 8, SYSUI_DUO = 16, SYSUI_DUO_STACKED = 32 };                  // its engine declares settings: Game > Engine settings

// Actions for the caller (sysui_frame's return value).
enum { SYSUI_ACT_NONE = 0, SYSUI_ACT_CLOSED, SYSUI_ACT_QUIT, SYSUI_ACT_SUSPEND, SYSUI_ACT_DASHBOARD, SYSUI_ACT_MICRO,
       SYSUI_ACT_SHUTDOWN, SYSUI_ACT_RESTART, SYSUI_ACT_VISUALISER };   // the save-first stop (safestop.h)
// A MICRO action keeps the panel and host paused; the glue opens this app
// over it and redraws after its window closes.
const char *sysui_micro_requested(void);
// docs/minidash-tabs.md: the requested microapp was opened from its own tab:
// the tab's id ("" = from the Apps list); *compact = the app lays itself out in the tab body.
const char *sysui_micro_tab(int *compact);
// The tab app the kernel runs ("" = none), and whether it is still starting.
void sysui_tab_hosted(const char *app, int loading);
// The open tab shows app (its parked window belongs on screen).
int  sysui_tab_shows(const char *app);
// The open app tab's body in panel pixels; -1 if not on an app tab.
int  sysui_tab_body(int *x, int *y, int *w, int *h);
// A parked tab app gave the input back: dt = -1 / +1 (LB / RB), 0 = it unfocused itself.
void sysui_tab_from_app(int dt);
int  sysui_tab_dock(void);
void sysui_tab_player(void);

// Open the panel at `page`; title = what is running ("" for none).
void sysui_open(int page, const char *title, unsigned caps);
// The same, opened without a key press (a remote request, pinctl ui
// overlay.*): keys_down (kbd_poll() mask) are the keys held when it came; they
// stay ignored until released, and any other key down at the first frame is
// a press. sysui_open instead waits for a full release (the opening press).
void sysui_open_unpressed(int page, const char *title, unsigned caps, unsigned keys_down);
// The same for a program's request (sys_open_page): SYSUI_PAGE_WIFI opens
// without Home under it, so Back closes the panel, back to the program.
void sysui_open_root(int page, const char *title, unsigned caps);
void sysui_close(void);
int  sysui_active(void);
void sysui_visualiser_return(long t);   // redisplay the existing panel without changing focus

// One step while open: t = ms (any monotonic base), keys = kbd_poll() mask,
// hid = kbd_report() (8-byte boot report, may be 0). Redraws the panel when
// needed. Returns SYSUI_ACT_*; the panel is already closed for CLOSED, QUIT
// and SUSPEND.
int  sysui_frame(long t, unsigned keys, const unsigned char *hid);

// The panel's pixels (XRGB8888) and placement on a scr_w x scr_h screen,
// valid while open. *dirty = 1 if they changed since the last call.
const uint32_t *sysui_panel(int scr_w, int scr_h, int *x, int *y, int *w, int *h, int *pitch, int *dirty);
// Glass (sysui_glass.h): the theme's Glass blur read at open (0 = none, or
// closed), and the panel's background built from the frame under it (SU_PW x
// h, malloc'd; the panel frees it when it closes or reopens). NULL = plain.
int  sysui_glass_strength(void);
void sysui_glass_take(uint32_t *px, int h);
// The same before its scale-up (lw x lh; the panel is its columns [cx, cx + cw)),
// which the GPU scales itself (mdg.h). malloc'd, freed with the panel.
void sysui_glass_take_small(uint32_t *lo, int lw, int lh, int cx, int cw);
// How the last panel frame was drawn: MDG_OK = the GPU, else the MDG_* reason
// the CPU drew it; its time (us, by sysui_panel_clock) and the frame count.
int  sysui_panel_mode(uint32_t *us, unsigned *frames);
extern uint64_t (*sysui_panel_clock)(void);

// System status for the Home page (the dashboard's old "Game card" panel).
// Filled by sysui_sys_info() (sysui_sys.c on the Pi; the host test fakes
// it) when the panel opens and once a second while it is open: nothing
// runs while it is closed.
enum { SYSUI_CARD_NONE = 0, SYSUI_CARD_READY, SYSUI_CARD_BUSY, SYSUI_CARD_PROBLEM, SYSUI_CARD_NOT_SET_UP };
enum { SYSUI_NET_OFFLINE = 0, SYSUI_NET_ETHERNET, SYSUI_NET_WIFI, SYSUI_NET_CONNECTING, SYSUI_NET_NO_CABLE };
#define SYSUI_ACCTS 3
struct sysui_sys {
    int      card;                  // SYSUI_CARD_*
    char     card_name[24];         // volume label ("" = "Game card")
    char     card_detail[48];       // busy / problem text
    uint64_t card_size, card_free;
    int      sys_ok;                // system key mounted
    uint64_t sys_size, sys_free;
    int      net;                   // SYSUI_NET_*
    char     ssid[33];
    int      rssi;                  // dBm (Wi-Fi), 0 unknown
    char     ip[16];
    int      n_acct;
    struct { char store[40], user[40]; } acct[SYSUI_ACCTS];   // signed-in stores only
    int64_t  utc_min;               // Unix minutes (UTC), -1 = clock not set
    int      stop_wait;             // a system update's restart waits for a game: SS_FAIL_* (safestop.h), 0 none
    char     stop_title[40];        // that game
    char     os_parked[16];         // an OS update that failed its trial here and is parked (sysupdate.h): its version, "" none
};
void sysui_sys_info(struct sysui_sys *out);
// The dashboard's theme (theme.json: mode, accent) when the panel opens:
// 0 filled, -1 none (the default look). sysui_sys.c on the Pi.
struct guest_theme;
int  sysui_theme_info(struct guest_theme *t);
// Which bumper names to show: the first connected pad's family.
enum { SYSUI_PAD_XBOX = 0, SYSUI_PAD_PLAYSTATION, SYSUI_PAD_NINTENDO, SYSUI_PAD_GENERIC };   // GENERIC: A B X Y without colours
int  sysui_pad_style(void);                 // the pad used last (else the first connected)
// That pad has the Nintendo button layout on (Devices tab): its A is on the
// right, so the confirm glyph is the east button. Weak: 0 where not linked.
int  sysui_pad_swapped(void) __attribute__((weak));
int  sysui_input_pad(void);                 // 1 = a pad was used last, 0 = a keyboard

// Open a page / close the overlay. Host fixtures provide the HVS/loader adapter.
void sysui_overlay_open(int page);
// Opened by a program (abi.c sys_open_page): sysui_open_root.
void sysui_overlay_open_page(int page);
// Opened by a remote request (remote.c h_debug_navigate): sysui_open_unpressed
// with the keys held now, so a remote key sent next is not taken for the
// opening press.
void sysui_overlay_open_remote(int page);
void sysui_overlay_close(void);
#ifndef HOST
// Kernel glue (loader.c, abi.c, kernel.c call these; PLATFORM_PLAN.md 6c).
// Home key: open at Home / close.
void sysui_overlay_toggle(void);
void sysui_overlay_open_quit(void);       // Home held on a game that cannot leave: the mini-dash on its Quit question
// Every frame while sysui_active(): reads input, runs the page, puts the
// panel on HVS overlay slot SYSUI_SLOT (or takes it off), and turns QUIT /
// SUSPEND into loader_request_quit / loader_request_suspend. The caller
// still flips the display as usual (the plane shows from the next flip).
void sysui_surface_updated(void);       // a changed live texture was resolved this frame
void sysui_prepare_frame(void);
void sysui_overlay_frame(void);
#endif

#endif
