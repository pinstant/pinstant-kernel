// xfer.h - the transfer card: one small OS progress card for downloads,
// uploads and installs (pin_transfer.h for programs; the kernel's own remote
// uploads, background system updates and storage jobs report directly).
// Several running transfers merge into one card with a combined bar; one
// that ends shows "Installed ..." (or its error) briefly. Drawn in the toast
// corner (toast.c's notifications.json position), stacked under a toast that
// shows, on its own HVS overlay (hvs.c OV_XFER), at most a few redraws a
// second. Hidden under Do Not Disturb, for a muted app, over the mini-dash
// and screensavers. GPL-2.0-or-later (this project).
#ifndef XFER_H
#define XFER_H

#include <stdint.h>
#include <stddef.h>
#include "pin_transfer.h"
#include "toast.h"

// ---- pure part (test/xfer_host) --------------------------------------------
#define XFER_MAX        8
#define XFER_SAMPLES    16
#define XFER_SAMPLE_US  200000ULL        // one speed sample per 200 ms
#define XFER_WINDOW_US  3000000ULL       // speed = average over the last 3 s
#define XFER_DONE_US    3000000ULL       // "Installed ..." stays 3 s
#define XFER_FAIL_US    6000000ULL       // an error stays 6 s
#define XFER_STALE_US   60000000ULL      // a running one nobody reports for 60 s is dropped
#define XFER_LINGER_MAX_US 30000000ULL   // an ended one never drawn (hidden meanwhile) goes after 30 s
// A title may name where it comes from after this byte: "kernel8.img\x1f" "from DevKit01".
// The card keeps that part visible and cuts the name instead.
#define XFER_SRC_SEP    '\x1f'

struct xfer_ent {
    int used;
    char owner[65];                      // "" = the system
    uint32_t id;
    uint32_t kind, state, flags;
    uint64_t done, total;
    char title[48], detail[64];
    char app[65];                        // an app id whose display title replaces the name (xfer_frame)
    uint64_t t_touch, t_end;
    uint64_t t_shown;                    // when its end was first on screen: "Installed" counts from there
    struct { uint64_t t, d; } s[XFER_SAMPLES];
    int sn, sh;                          // samples held, next slot
};
struct xfer_tab { struct xfer_ent e[XFER_MAX]; };

// A report (pin_transfer.h fields). 0 ok, PIN_E_NOSPC (-28 style: XFER_E_FULL) when full.
#define XFER_E_FULL (-1)
int  xfer_tab_report(struct xfer_tab *t, const char *owner, uint32_t id, uint32_t kind, uint32_t state,
                     uint32_t flags, uint64_t done, uint64_t total, const char *title, const char *detail,
                     uint64_t now);
// Speed samples (every XFER_SAMPLE_US) and expiry. Call a few times a second.
void xfer_tab_tick(struct xfer_tab *t, uint64_t now);
// The owner exited: its running transfers go (nothing shown).
void xfer_tab_drop_owner(struct xfer_tab *t, const char *owner);
// The card is on screen now: ended ones start their 3 s (6 s) from here.
void xfer_tab_shown(struct xfer_tab *t, uint64_t now);
// The name part of a title ("name" or "name\x1fsource") replaced, the source kept.
void xfer_title_rename(char *title, size_t n, const char *name);
// The app id a package file name stands for: "org.x.y-3.tar.zst" -> "org.x.y"; 0 if not a package.
int  xfer_pkg_app(const char *file, char *app, size_t n);
// Smoothed bytes/s of one entry (0 = not known yet).
uint64_t xfer_ent_speed(const struct xfer_ent *e, uint64_t now);

// What the card shows. pct 0..1000, -1 = indeterminate. tone: 0 running,
// 1 done (success colour), 2 failed (error colour).
struct xfer_view { int pct, tone, n_running; char title[96], line[96]; };
// 0 = nothing to show (none, Do Not Disturb, all muted).
int  xfer_tab_view(const struct xfer_tab *t, const struct toast_cfg *cfg, uint64_t now, struct xfer_view *v);

// "12.4 MB", "980 KB", "512 B"; "12.4 of 48.0 MB" (unit from the total).
void xfer_fmt_bytes(char *out, size_t n, uint64_t b);
void xfer_fmt_pair(char *out, size_t n, uint64_t done, uint64_t total);
// "27 s left", "4 min left", "1 h 5 min left".
void xfer_fmt_eta(char *out, size_t n, uint64_t secs);

// The card's picture (pure, so the host test can render it): w x h XRGB with
// per-pixel alpha corners. tick moves the indeterminate bar.
#define XFER_CW 440
#define XFER_CH 92
struct xfer_colors { uint32_t bg, line, text, dim, accent, ok, err; };
void xfer_render(uint32_t *px, const struct xfer_view *v, const struct xfer_colors *c, uint64_t tick);

// ---- kernel part -----------------------------------------------------------
#ifndef XFER_HOST
struct prog;
// The kernel's own transfers (owner "" = the system). Any core; cheap: call
// per chunk. id from xfer_new_id().
int      xfer_report(const char *owner, uint32_t id, uint32_t kind, uint32_t state, uint32_t flags,
                     uint64_t done, uint64_t total, const char *title, const char *detail);
uint32_t xfer_new_id(void);
void     xfer_owner_gone(const char *owner);
// The transfer is (or installs) this app: its display title is shown once known.
void     xfer_set_app(const char *owner, uint32_t id, const char *app_id);
// The upload id was a package now being installed from the inbox: the card
// shows "Installing <title>" from storage_progress() and its end.
void     xfer_follow_install(const char *owner, uint32_t id, const char *title);
// toast_frame (every pause point of the front program): sample, place, redraw.
void     xfer_frame(struct prog *front);
#endif

#endif
