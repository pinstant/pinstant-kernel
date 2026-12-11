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
       SYSUI_CAN_ENGSET = 8 };                  // its engine declares settings: Game > Engine settings

// Actions for the caller (sysui_frame's return value).
enum { SYSUI_ACT_NONE = 0, SYSUI_ACT_CLOSED, SYSUI_ACT_QUIT, SYSUI_ACT_SUSPEND, SYSUI_ACT_DASHBOARD, SYSUI_ACT_MICRO,
       SYSUI_ACT_SHUTDOWN, SYSUI_ACT_RESTART };   // the save-first stop (safestop.h)
// A MICRO action keeps the panel and host paused; the glue opens this app
// over it and redraws after its window closes.
const char *sysui_micro_requested(void);

// Open the panel at `page`; title = what is running ("" for none).
void sysui_open(int page, const char *title, unsigned caps);
// The same, opened without a key press (a remote request, pinctl ui
// overlay.*): keys_down (kbd_poll() mask) are the keys held when it came; they
// stay ignored until released, and any other key down at the first frame is
// a press. sysui_open instead waits for a full release (the opening press).
void sysui_open_unpressed(int page, const char *title, unsigned caps, unsigned keys_down);
void sysui_close(void);
int  sysui_active(void);

// One step while open: t = ms (any monotonic base), keys = kbd_poll() mask,
// hid = kbd_report() (8-byte boot report, may be 0). Redraws the panel when
// needed. Returns SYSUI_ACT_*; the panel is already closed for CLOSED, QUIT
// and SUSPEND.
int  sysui_frame(long t, unsigned keys, const unsigned char *hid);

// The panel's pixels (XRGB8888) and placement on a scr_w x scr_h screen,
// valid while open. *dirty = 1 if they changed since the last call.
const uint32_t *sysui_panel(int scr_w, int scr_h, int *x, int *y, int *w, int *h, int *pitch, int *dirty);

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
enum { SYSUI_PAD_XBOX = 0, SYSUI_PAD_PLAYSTATION, SYSUI_PAD_NINTENDO };
int  sysui_pad_style(void);                 // the pad used last (else the first connected)
// That pad has the Nintendo button layout on (Devices tab): its A is on the
// right, so the confirm glyph is the east button. Weak: 0 where not linked.
int  sysui_pad_swapped(void) __attribute__((weak));
int  sysui_input_pad(void);                 // 1 = a pad was used last, 0 = a keyboard

// Open a page / close the overlay. Host fixtures provide the HVS/loader adapter.
void sysui_overlay_open(int page);
// Opened by a remote request (remote.c h_debug_navigate): sysui_open_unpressed
// with the keys held now, so a remote key sent next is not taken for the
// opening press.
void sysui_overlay_open_remote(int page);
void sysui_overlay_close(void);
#ifndef HOST
// Kernel glue (loader.c, abi.c, kernel.c call these; PLATFORM_PLAN.md 6c).
// Home key: open at Home / close.
void sysui_overlay_toggle(void);
// Every frame while sysui_active(): reads input, runs the page, puts the
// panel on HVS overlay slot SYSUI_SLOT (or takes it off), and turns QUIT /
// SUSPEND into loader_request_quit / loader_request_suspend. The caller
// still flips the display as usual (the plane shows from the next flip).
void sysui_overlay_frame(void);
#endif

#endif
