// toast.h - small notification cards drawn by the OS (docs/modal-apps.md,
// "Toasts"). Microapps (UI or background tick) and the system post them;
// the kernel draws a themed card ONCE into a buffer on its own HVS overlay
// (slot 4, over games too) and only moves the plane while it slides in and
// out: a running game does no work for it. Home / Guide while one shows
// follows its action (a deep link). GPL-2.0-or-later (this project).
#ifndef TOAST_H
#define TOAST_H

#include <stdint.h>
#include <stddef.h>

// ---- pure part (test/toast_host) -----------------------------------------

#define TOAST_HIGH     (1u << 0)        // urgent: 6 s instead of 4, accent edge
#define TOAST_NO_OPEN  (1u << 1)        // Home while it shows does nothing special

// Action targets (what Home / Guide opens). SELF = the posting microapp,
// opened over the mini-dash with argv[1] = "open=<arg>". The rest are
// dashboard routes (the shell gets PIN_EV_OPEN_ROUTE and reads route + arg).
enum {
    TT_NONE = 0,
    TT_SELF,           // the microapp itself
    TT_LIBRARY,        // dashboard: Library (arg: app id to focus, optional)
    TT_APP,            // dashboard: an app's page (arg: app id)
    TT_UPDATES,        // dashboard: Settings > System update
    TT_DOWNLOADS,      // dashboard: downloads (arg: download / app id)
    TT_STORE,          // dashboard: store page (arg: app id)
    TT_SETTINGS,       // dashboard: a settings page (arg: page name)
    TT_COUNT
};
const char *toast_route_name(int target);       // "library", ... ; "" for NONE/SELF
int toast_route_from_name(const char *name);    // -> TT_*, TT_NONE if unknown

struct toast_item {
    char app_id[65];          // "" = the system
    char title[48];
    char body[96];
    uint32_t flags;
    int  target;
    char arg[64];
    int  merged;              // how many posts this one stands for (1 = itself)
};

// notifications.json (Settings > Notifications, agent D):
// {"dnd": false, "muted": ["org.example.app", ...], "position": "top-right"}
#define TOAST_MUTED_MAX 16
enum { TOAST_TOP_RIGHT = 0, TOAST_TOP_LEFT, TOAST_BOTTOM_RIGHT, TOAST_BOTTOM_LEFT };
struct toast_cfg { int dnd; int position; int n_muted; char muted[TOAST_MUTED_MAX][65]; };
void toast_cfg_parse(const char *js, size_t n, struct toast_cfg *c);

// Rate limit per app: one shown per TOAST_RATE_US; more inside the window
// are merged into one held toast ("3 new: <latest>") shown when it ends.
#define TOAST_RATE_US   10000000ULL
#define TOAST_RATE_APPS 16
#define TOAST_QMAX      8
struct toast_state {
    struct toast_item q[TOAST_QMAX];
    int qn;
    struct { char id[65]; uint64_t last_us; int held_n; struct toast_item held; } rate[TOAST_RATE_APPS];
};
enum { TOAST_QUEUED = 0, TOAST_MERGED = 1, TOAST_DROPPED = -1 };
// A new post at now: queued, merged into the held one, or dropped (Do Not
// Disturb, muted, queue full). System toasts (app_id "") are not rate-limited.
int  toast_admit(struct toast_state *s, const struct toast_cfg *c, const struct toast_item *t, uint64_t now);
// Release held toasts whose window has passed (into the queue). Count.
int  toast_release(struct toast_state *s, uint64_t now);
// Take the next toast to show. 0 if none.
int  toast_pop(struct toast_state *s, struct toast_item *out);

// Slide in (250 ms), hold, slide out (250 ms). x of the card's left edge for
// a card w wide whose resting x is x_rest on a screen sw wide; returns 0
// once it is gone (t >= duration).
#define TOAST_SLIDE_US 250000ULL
int  toast_slide_x(uint64_t t_us, uint64_t dur_us, int x_rest, int w, int sw, int *x);

// What Home / Guide does with the toast on screen.
enum { TH_NONE = 0,            // no toast, or no action: the normal Home
       TH_OPEN_MICRO,          // open the microapp (game paused under the mini-dash)
       TH_ROUTE_NOW,           // the dashboard is in front: send it the route
       TH_ROUTE_OFFER };       // a game runs: mini-dash with "Open in dashboard" (suspends it)
int  toast_home_decide(const struct toast_item *t, int shown, int dashboard_in_front);

// ---- kernel part ---------------------------------------------------------
#ifndef TOAST_HOST
struct prog;
// Post one (the system: app_id NULL or ""). 0 queued / shown, 1 merged, < 0 dropped.
int  toast_post(const char *app_id, const char *title, const char *body, uint32_t flags,
                int target, const char *arg);
// ABI entry (proposed rc8 "toast"): p = the caller; t = struct pin_toast.
int  toast_abi(struct prog *p, const void *t);
// The volume card (volkeys.c): shown at once over any other toast (which
// shows again after it), redrawn in place by the next call while it is up,
// gone 2 s after the last. level 0..100 draws the bar; -1 = muted (empty).
// app_id: whose icon ("" = the system). Not over the mini-dash.
int  toast_volume(const char *app_id, const char *title, const char *body, int level);
// Every pause point (guest_frame): release held, show the next, slide.
void toast_prepare_frame(void);
void toast_frame(struct prog *front);
int toast_loading_frame(struct prog *front);
// Home / Guide pressed: 1 if a toast took it (loader_overlay_toggle).
int  toast_home(void);
// Warm the icon cache for app id (dashboard idle time only: decoding).
void toast_warm_icon(const char *app_id);
// For the dashboard / mini-dash: a pending dashboard route (set by Home on a
// toast, or by the mini-dash's "Open in dashboard"). 1 = one was taken.
int  toast_take_route(char route[32], char arg[64]);
// ABI entry (proposed rc8 "route_take", shells only): after PIN_EV_OPEN_ROUTE
// the dashboard reads the route ("library", "app", "updates", ...) and its
// arg, and calls its dashboard_open(route, arg). 1 = one, 0 = none.
int  toast_abi_route_take(char *route, uint32_t route_n, char *arg, uint32_t arg_n);
// guest.c: Home on a microapp's toast -> open it with this arg. 1 = one was taken.
int  toast_take_micro(char id[65], char arg[64]);
#define TOAST_EV_OPEN_ROUTE 41      // proposal PIN_EV_OPEN_ROUTE (docs/modal-apps-abi.patch)
// The mini-dash (agent G): a route offer to show as "Open in dashboard";
// accept = suspend the game, the dashboard opens on the route.
int  toast_route_offer(char title[48], char route[32], char arg[64]);
void toast_route_accept(void);
// xfer.c (the transfer card): Settings > Notifications (dnd, muted, the
// corner), and the height of the toast showing now (0 = none) to stack under.
const struct toast_cfg *toast_config(void);
int  toast_card_height(void);
#endif

#endif
