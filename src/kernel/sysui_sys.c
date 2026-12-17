// sysui_sys.c - the mini-dash's system status (the dashboard's old "Game card"
// panel): game card, system key, network, store sign-ins, the time (UTC).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// sysui.c calls sysui_sys_info() when the panel opens and once a second while
// the Home page shows; nothing here runs while the panel is closed. Every
// source is cached, so a call is a few struct copies: storage_info() is the
// card driver's cached state, net_status() a copy, f_getfree() on the system
// key uses FatFs' cached free count after its first call (made at most once
// a minute here), and stores.json is read through shell_host.c's read-only
// parser at most every 30 s. Tokens never leave shell_host.c: only the
// display / user name of signed-in stores comes back.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "sysui.h"
#include "storage.h"
#include "sysdrive.h"
#include "kernel.h"
#include "../net/net.h"
#include "../ui/pin_shell.h"
#include "../fatfs/ff.h"

#define WREF __attribute__((weak))
WREF void storage_info(storage_info_t *out);
WREF int safestop_waiting(char *title, int n);   // safestop_sys.c
WREF int sysupdate_os_parked(char *ver, size_t n);   // sysupdate.c
WREF void net_status(struct net_status *st);
WREF char *net_ip_str(uint32_t ip, char *buf);
WREF int sysdrive_mounted(void);
WREF uint32_t sysdrive_generation(void);
WREF int64_t st_wall_time(void);
WREF int pin_shell_store_count(void);
WREF int pin_shell_store_info(int s, struct pin_store_info *out);

static uint64_t ms(void) { return read_cntpct() * 1000 / read_cntfrq(); }

static struct { uint64_t t; uint32_t gen; int ok; uint64_t size, free; } sk;
static struct { uint64_t t; int n; struct { char store[40], user[40]; } a[SYSUI_ACCTS]; } ac;

static void sys_key(struct sysui_sys *o, uint64_t now)
{
    int m = sysdrive_mounted && sysdrive_mounted();
    uint32_t g = sysdrive_generation ? sysdrive_generation() : 0;
    if (!m) { sk.ok = 0; sk.t = 0; }
    else if (!sk.t || g != sk.gen || now - sk.t > 60000) {
        DWORD fre = 0;
        FATFS *fs;
        sk.t = now ? now : 1;
        sk.gen = g;
        sk.ok = f_getfree(SYS_DRV, &fre, &fs) == FR_OK;
        if (sk.ok) {
            sk.size = (uint64_t)(fs->n_fatent - 2) * fs->csize * 512;
            sk.free = (uint64_t)fre * fs->csize * 512;
        }
    }
    o->sys_ok = sk.ok;
    o->sys_size = sk.size;
    o->sys_free = sk.free;
}

static void accounts(struct sysui_sys *o, uint64_t now)
{
    if ((!ac.t || now - ac.t > 30000) && pin_shell_store_count && pin_shell_store_info) {
        ac.t = now ? now : 1;
        ac.n = 0;
        int n = pin_shell_store_count();
        for (int i = 0; i < n && ac.n < SYSUI_ACCTS; i++) {
            struct pin_store_info si;
            if (pin_shell_store_info(i, &si) || !si.signed_in || !si.user_name[0]) continue;
            snprintf(ac.a[ac.n].store, sizeof ac.a[0].store, "%s", si.name);
            snprintf(ac.a[ac.n].user, sizeof ac.a[0].user, "%s", si.user_name);
            ac.n++;
        }
    }
    o->n_acct = ac.n;
    memcpy(o->acct, ac.a, sizeof o->acct);
}

void sysui_sys_info(struct sysui_sys *o)
{
    uint64_t now = ms();
    memset(o, 0, sizeof *o);
    // Game card
    if (storage_info) {
        storage_info_t si;
        memset(&si, 0, sizeof si);
        storage_info(&si);
        switch (si.state) {
        case CARD_READY: case CARD_NEWER: o->card = SYSUI_CARD_READY; break;
        case CARD_NONE: o->card = SYSUI_CARD_NONE; break;
        case CARD_BUSY: o->card = SYSUI_CARD_BUSY; snprintf(o->card_detail, sizeof o->card_detail, "%s", si.busy_text); break;
        case CARD_ERROR: case CARD_UNREADABLE: o->card = SYSUI_CARD_PROBLEM; snprintf(o->card_detail, sizeof o->card_detail, "%s", si.error); break;
        default: o->card = SYSUI_CARD_NOT_SET_UP; break;
        }
        snprintf(o->card_name, sizeof o->card_name, "%s", si.label);
        o->card_size = si.size_bytes;
        o->card_free = si.free_bytes;
    }
    sys_key(o, now);
    // Network: the default route (ethernet whenever it has an address, else Wi-Fi)
    o->net = SYSUI_NET_OFFLINE;
    if (net_status) {
        struct net_status st;
        memset(&st, 0, sizeof st);
        net_status(&st);
        if (st.inited && st.has_ip) {
            o->net = st.iface == NET_IF_WIFI ? SYSUI_NET_WIFI : SYSUI_NET_ETHERNET;
            if (net_ip_str) net_ip_str(st.ip, o->ip);
        } else if (st.inited && (st.link || st.wifi_state == NET_WIFI_JOINING || st.wifi_state == NET_WIFI_CONNECTED))
            o->net = SYSUI_NET_CONNECTING;
        else if (st.inited && st.wifi_state <= NET_WIFI_OFF)
            o->net = SYSUI_NET_NO_CABLE;
        if (o->net == SYSUI_NET_WIFI) {
            snprintf(o->ssid, sizeof o->ssid, "%s", st.ssid);
            o->rssi = st.rssi;
        }
    }
    accounts(o, now);
    int64_t t = st_wall_time ? st_wall_time() : 0;
    o->utc_min = t > 0 ? t / 60 : -1;
    if (safestop_waiting) o->stop_wait = safestop_waiting(o->stop_title, (int)sizeof o->stop_title);
    if (!sysupdate_os_parked || !sysupdate_os_parked(o->os_parked, sizeof o->os_parked)) o->os_parked[0] = 0;
}

// ---- theme (Settings > Theme, the dashboard's theme.json) ------------------------
// Read when the panel opens (a small file; the program is paused then), so a
// change in Settings shows the next time it opens. Same parser as guests.
#include <stdlib.h>
#include "guest.h"
WREF void *st_read_file(const char *path, size_t max, size_t *n);

int sysui_theme_info(struct guest_theme *t)
{
    if (!st_read_file || !sysdrive_mounted || !sysdrive_mounted()) return -1;
    size_t n = 0;
    char *js = st_read_file(SYS_DRV "/system/config/theme.json", 8192, &n);
    if (!js) return -1;
    guest_theme_from_json(js, n, t);
    free(js);
    return 0;
}

// ---- bumper names for the tab hints: the first connected pad's family ---------------
#include "gamepad.h"
#include "sysui_int.h"
WREF int gamepad_state(int slot, struct pad_state *out);
WREF int gamepad_swapped(int slot);
WREF int gamepad_last_swapped(void);
// The dashboard's rule (its main.c style_kind): PlayStation and Switch pads
// have their own glyphs, every other pad (Xbox, generic HID) the Xbox set.
static int style_kind(int kind)
{
    return kind == PAD_KIND_PS4 || kind == PAD_KIND_PS5 ? SYSUI_PAD_PLAYSTATION
         : kind == PAD_KIND_SWITCH ? SYSUI_PAD_NINTENDO : SYSUI_PAD_XBOX;
}
WREF int input_last_device(int *pad_kind);
WREF const unsigned char *kbd_report(void);
// The input used last, the dashboard's way (its main.c): what the kernel saw
// (input_last_device, which also covers the game that was running), then,
// polled every frame the panel is open, the moment the other device is used
// (a key or button going down, the left stick past 20000; Guide doesn't count).
static int in_style = -1, in_swap, seen_dev = -1, seen_kind, stick_held[PAD_MAX];
static struct su_follow follow;
// HNT1 (inputhint.c) when linked: the kernel's one record of the device used
// last (mouse included) and the pad's family and layout, the same one every
// program's control hints read (docs/control-hints.md).
#include "inputhint.h"
WREF int inputhint_get(struct pin_input_hint *out);
static int hnt(struct pin_input_hint *h) { return inputhint_get && !inputhint_get(h); }
int sysui_input_pad(void)
{
    struct pin_input_hint h;
    if (hnt(&h)) return h.device == PIN_HINT_DEV_PAD;
    int kind = 0, dev = input_last_device ? input_last_device(&kind) : 0;
    if (dev != seen_dev || kind != seen_kind) {
        seen_dev = dev; seen_kind = kind;
        follow.pad = dev != 0;
        if (dev && kind) { in_style = style_kind(kind); in_swap = gamepad_last_swapped ? gamepad_last_swapped() : 0; }
    }
    const unsigned char *r = kbd_report ? kbd_report() : 0;
    int kb_any = r && (r[0] || r[2]), pad_any = 0, sty = in_style, swp = in_swap;
    struct pad_state ps;
    for (int i = 0; gamepad_state && i < PAD_MAX; i++) {
        if (gamepad_state(i, &ps)) { stick_held[i] = 0; continue; }
        // a stick that trembles near the threshold is one push, not many (su_stick_pushed)
        if (su_stick_pushed(&stick_held[i], ps.axis[PAD_AX_LX], ps.axis[PAD_AX_LY]) || (ps.buttons & ~(1u << PAD_GUIDE))) {
            pad_any = 1; sty = style_kind(ps.kind); swp = gamepad_swapped ? gamepad_swapped(i) : 0;
        }
    }
    int was = follow.pad_was;
    if (su_follow_input(&follow, kb_any, pad_any) && pad_any && !was) { in_style = sty; in_swap = swp; }
    return follow.pad;
}
// The family of the pad used last; before any pad has been, the first connected one.
int sysui_pad_style(void)
{
    struct pin_input_hint h;
    if (hnt(&h) && h.pad_kind)
        return h.family == PIN_HINT_FAMILY_PLAYSTATION ? SYSUI_PAD_PLAYSTATION : h.family == PIN_HINT_FAMILY_NINTENDO ? SYSUI_PAD_NINTENDO
             : h.family == PIN_HINT_FAMILY_GENERIC ? SYSUI_PAD_GENERIC : SYSUI_PAD_XBOX;
    if (in_style >= 0) return in_style;
    struct pad_state ps;
    for (int i = 0; gamepad_state && i < PAD_MAX; i++)
        if (!gamepad_state(i, &ps)) return style_kind(ps.kind);
    return SYSUI_PAD_XBOX;
}
int sysui_pad_swapped(void)
{
    struct pin_input_hint h;
    if (hnt(&h) && h.pad_kind) return (h.flags & PIN_HINT_F_SWAPPED) != 0;
    if (in_style >= 0) return in_swap;
    struct pad_state ps;
    for (int i = 0; gamepad_state && i < PAD_MAX; i++)
        if (!gamepad_state(i, &ps)) return gamepad_swapped ? gamepad_swapped(i) : 0;
    return 0;
}
