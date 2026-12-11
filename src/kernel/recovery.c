#include "appthreads.h"
// recovery.c - the kernel's recovery screen (see recovery.h). Drawn on the
// CPU framebuffer in the pinstant design system's look: void background, the
// top-bar lockup (master logo, only scaled), an eyebrow + title + body, a
// carbon status card with the gradient progress bar, pill buttons with the
// focus ring, and the remote-tools card. Text is Plus Jakarta Sans
// (recovery_font.h, made by tools/make_boot_logo.py). GPL-2.0-or-later. Agent D.
#include <string.h>
#include <stdio.h>
#include "recovery.h"
#include "logo.h"
#include "fb.h"
#include "kbd.h"
#include "recovery_font.h"
#include "../ui/pin_shell.h"
#if USE_REMOTE
#include "../net/remote.h"
#endif

// design-system tokens (src/ui/ui_tokens.h), 0xRRGGBB
#define VOID_BG    0x0D0B10
#define CARBON     0x17141C
#define GRAPHITE   0x25212B
#define SLATE      0x39333F
#define MIST       0xB8B2C0
#define WHITE      0xFFFFFF
#define RASP_LIGHT 0xC55A81
#define RASP_CORE  0xA32258
#define RASP_DEEP  0x691536
#define C_ERROR    0xF06464
#define C_SUCCESS  0x48C78E
#define C_WARNING  0xF2B84B

#define SAFE_X 96
#define SAFE_Y 54
#define COL_W  1100            // content column, centred

// Remote-tools info source; the host harness (test/render_test.c) points it
// at its own data.
#if USE_REMOTE
void (*recovery_remote_info)(struct pin_remote_info *) = remote_shell_info;
int (*recovery_devmode_set)(int on) = remote_set_enabled;     // (agent C) the "Developer mode" button
#else
void (*recovery_remote_info)(struct pin_remote_info *);
int (*recovery_devmode_set)(int on);
#endif
static struct pin_remote_info rr_cached;                        // remote info, read at most once a second
static long rr_cached_t = -1000000;

// No libm in the kernel: the A72's fsqrt directly (host builds: the builtin).
static inline float rsqrt_(float x)
{
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

static inline unsigned blend(unsigned d, unsigned s, unsigned a)   // a 0..255
{
    unsigned rb = ((s & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a)) >> 8;
    unsigned g = ((s & 0x00FF00) * a + (d & 0x00FF00) * (255 - a)) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static int g_alpha = 255;      // global fade (0..255) for the frame

static inline void put(int x, int y, unsigned c, unsigned a)
{
    if ((unsigned)x >= width || (unsigned)y >= height) return;
    a = a * (unsigned)g_alpha / 255;
    if (!a) return;
    unsigned *p = (unsigned *)(fb + y * pitch) + x;
    *p = a >= 255 ? c : blend(*p, c, a);
}

static void fill(int x, int y, int w, int h, unsigned c)
{
    for (int j = y; j < y + h; j++) {
        if ((unsigned)j >= height) continue;
        unsigned *row = (unsigned *)(fb + j * pitch);
        for (int i = x < 0 ? 0 : x; i < x + w && i < (int)width; i++)
            row[i] = g_alpha >= 255 ? c : blend(row[i], c, (unsigned)g_alpha);
    }
}

// Anti-aliased rounded rect; col(i) gives the colour at column offset i
// (gradients), or c when col is NULL.
static unsigned grad_c0, grad_c1;
static unsigned grad_at(int i, int w)
{
    unsigned a = w > 1 ? (unsigned)(i * 255 / (w - 1)) : 0;
    return blend(grad_c0, grad_c1, a);
}

static void rrect_g(int x, int y, int w, int h, int r, unsigned c, int grad)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if ((unsigned)yy >= height) continue;
        // vertical distance into a corner (pixel centres)
        float dy = 0;
        if (j < r) dy = (float)r - (j + 0.5f);
        else if (j >= h - r) dy = (j + 0.5f) - (float)(h - r);
        for (int i = 0; i < w; i++) {
            float dx = 0;
            if (i < r) dx = (float)r - (i + 0.5f);
            else if (i >= w - r) dx = (i + 0.5f) - (float)(w - r);
            unsigned a = 255;
            if (dx > 0 && dy > 0) {
                float d = rsqrt_(dx * dx + dy * dy) - (float)r;   // > 0 outside
                if (d >= 0.5f) continue;
                if (d > -0.5f) a = (unsigned)((0.5f - d) * 255.0f);
            }
            put(x + i, yy, grad ? grad_at(i, w) : c, a);
        }
    }
}
#define rrect(x, y, w, h, r, c) rrect_g(x, y, w, h, r, c, 0)

// ---- text --------------------------------------------------------------
static const rf_glyph_t *glyph(const rf_face_t *f, unsigned char ch)
{
    if (ch == 0xB7) ch = 127;                      // middle dot
    if (ch < 32 || ch > 127) ch = '?';
    return &f->g[ch - 32];
}

static int text_w(const rf_face_t *f, const char *s, int track)
{
    int w = 0;
    for (; *s; s++) w += glyph(f, (unsigned char)*s)->adv + track;
    return w;
}

// y = top of the line (ascender); returns the end x.
static int g_dry;               // measure only (para heights)
static int text(const rf_face_t *f, int x, int y, const char *s, unsigned c, int track)
{
    if (g_dry) return x + text_w(f, s, track);
    for (; *s; s++) {
        const rf_glyph_t *g = glyph(f, (unsigned char)*s);
        const unsigned char *m = f->px + g->off;
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++)
                if (m[j * g->w + i]) put(x + g->ox + i, y + g->oy + j, c, m[j * g->w + i]);
        x += g->adv + track;
    }
    return x;
}

// Word-wrapped paragraph in [x, x+w); returns the y under it.
static int para(const rf_face_t *f, int x, int y, int w, int lh, const char *s, unsigned c)
{
    char line[200];
    while (*s) {
        int n = 0, last_sp = -1;
        while (s[n] && n < (int)sizeof line - 1) {
            line[n] = s[n];
            line[n + 1] = 0;
            if (s[n] == ' ') last_sp = n;
            if (text_w(f, line, 0) > w && last_sp > 0) { n = last_sp; break; }
            n++;
        }
        line[n] = 0;
        text(f, x, y, line, c, 0);
        y += lh;
        s += n;
        while (*s == ' ') s++;
    }
    return y;
}

// ---- pieces ------------------------------------------------------------
static void bar(int x, int y, int w, int h, int permille)
{
    rrect(x, y, w, h, h / 2, SLATE);
    if (permille <= 0) return;
    if (permille > 1000) permille = 1000;
    int fw = w * permille / 1000;
    if (fw < h) fw = h;
    grad_c0 = RASP_DEEP; grad_c1 = RASP_LIGHT;
    rrect_g(x, y, fw, h, h / 2, 0, 1);
}

// Indeterminate bar: a lit segment sliding along the track.
static void bar_busy(int x, int y, int w, int h, long t)
{
    rrect(x, y, w, h, h / 2, SLATE);
    int seg = w / 4, span = w + seg;
    int p = (int)(t % 1600) * span / 1600 - seg;
    int a = p < 0 ? 0 : p, b = p + seg > w ? w : p + seg;
    if (b - a < h) return;
    grad_c0 = RASP_DEEP; grad_c1 = RASP_LIGHT;
    rrect_g(x + a, y, b - a, h, h / 2, 0, 1);
}

// Focus ring (design system): a 3px void gap, then the raspberry-light ring
// out to 7px, plus a soft glow.
static void focus_ring(int x, int y, int w, int h, int r)
{
    for (int k = 22; k > 7; k -= 3) {              // glow, fading outwards
        unsigned a = (unsigned)(22 - k) * 6;
        int save = g_alpha;
        g_alpha = g_alpha * (int)a / 255;
        rrect(x - k, y - k, w + 2 * k, h + 2 * k, r + k, RASP_LIGHT);
        g_alpha = save;
    }
    rrect(x - 7, y - 7, w + 14, h + 14, r + 7, RASP_LIGHT);
    rrect(x - 3, y - 3, w + 6, h + 6, r + 3, VOID_BG);
}

#define BTN_H 64
static int button(int x, int y, const char *label, int primary, int focused)
{
    int w = text_w(&RF_LABEL, label, 0) + 2 * 36;
    if (focused) focus_ring(x, y, w, BTN_H, BTN_H / 2);
    rrect(x, y, w, BTN_H, BTN_H / 2, primary ? RASP_CORE : GRAPHITE);
    text(&RF_LABEL, x + 36, y + (BTN_H - RF_LABEL.line) / 2, label, WHITE, 0);
    return w;
}

static void fmt_mb(char *o, size_t n, uint64_t b)
{
    unsigned long t = (unsigned long)(b * 10 / (1024 * 1024));
    snprintf(o, n, "%lu.%lu MB", t / 10, t % 10);
}

// ---- the screen --------------------------------------------------------
static const char *const TITLES[] = {
    [RECOVERY_NO_DASHBOARD] = "No dashboard is installed",
    [RECOVERY_CHECKSUM] = "The dashboard failed its safety check",
    [RECOVERY_CRASHED] = "The dashboard stopped working",
    [RECOVERY_START_FAILED] = "The dashboard couldn't start",
    [RECOVERY_NO_DRIVE] = "No system drive found",
    [RECOVERY_USER] = "Recovery",
};
static const char *const BODIES[] = {
    [RECOVERY_NO_DASHBOARD] = "Your console needs a dashboard to show your games. It's fetched from the store and installed on the system drive.",
    [RECOVERY_CHECKSUM] = "Its files don't match what the store published, so it wasn't started. A fresh copy fixes this.",
    [RECOVERY_CRASHED] = "It closed unexpectedly 3 times in a row, so the console stopped trying. A fresh copy or the previous version usually fixes this.",
    [RECOVERY_START_FAILED] = "Something went wrong while starting it. A fresh copy or the previous version usually fixes this.",
    [RECOVERY_NO_DRIVE] = "The dashboard and your settings live on the pinstant USB key (PINSTANTSYS). Plug it in and restart.",
    [RECOVERY_USER] = "You held Esc while the console started. Reinstall the dashboard, go back to an earlier version, or restart.",
};

static int focus;                // index into the visible buttons
static unsigned last_keys;

int recovery_frame(long t, unsigned int keys, const recovery_state_t *st)
{
    // buttons shown: [Retry / Reinstall] [Try previous version] [Built-in] [Restart]
    int ids[7], nb = 0;
    int busy_dl = st->dl >= RECOVERY_DL_CHECKING && st->dl <= RECOVERY_DL_DONE;
    if (st->offer_wifi && st->dl == RECOVERY_DL_OFFLINE) ids[nb++] = RECOVERY_ACT_WIFI;
    if (st->dl == RECOVERY_DL_FAILED || (st->dl == RECOVERY_DL_IDLE && st->offer_install)) ids[nb++] = RECOVERY_ACT_RETRY;
    if (st->previous[0] && !busy_dl) ids[nb++] = RECOVERY_ACT_PREVIOUS;
    if (st->builtin && !busy_dl) ids[nb++] = RECOVERY_ACT_BUILTIN;
    if (st->previous_os[0] && !busy_dl) ids[nb++] = RECOVERY_ACT_PREVIOUS_OS;
    if (recovery_devmode_set && !busy_dl) ids[nb++] = RECOVERY_ACT_DEVMODE;
    ids[nb++] = RECOVERY_ACT_RESTART;
    if (focus >= nb) focus = nb - 1;

    unsigned press = keys & ~last_keys;
    last_keys = keys;
    int act = RECOVERY_ACT_NONE;
    if (t > 300) {               // ignore keys still held from before the screen
        if (press & K_LEFT && focus > 0) focus--;
        if (press & K_RIGHT && focus < nb - 1) focus++;
        if (press & (K_USE | K_FIRE)) act = ids[focus];
        if (act == RECOVERY_ACT_DEVMODE) {         // toggle here, so every caller gets it; show it at once
            recovery_devmode_set(!rr_cached.enabled);
            rr_cached_t = -1000000;
        }
    }

    // fade in over 300 ms
    g_alpha = 255;
    fill(0, 0, (int)width, (int)height, VOID_BG);
    g_alpha = t >= 300 ? 255 : (int)(t * 255 / 300);
    int la = g_alpha * 1000 / 255;

    // top bar: the lockup, and the screen name on the right
    logo_lockup_small(SAFE_X, 26, la);
    {
        const char *s = "Recovery";
        text(&RF_LABEL, (int)width - SAFE_X - text_w(&RF_LABEL, s, 0), 26 + (44 - RF_LABEL.line) / 2, s, MIST, 0);
    }

    int x = ((int)width - COL_W) / 2, y = 200;
    int reason = st->reason >= 0 && st->reason <= RECOVERY_USER ? st->reason : RECOVERY_START_FAILED;
    text(&RF_CAPTION, x, y, "SYSTEM RECOVERY", RASP_LIGHT, 3);
    y += 36;
    text(&RF_TITLE, x, y, TITLES[reason], WHITE, 0);
    y += 88;
    y = para(&RF_BODY, x, y, COL_W, 36, BODIES[reason], MIST);
    if (st->detail[0]) { y += 4; text(&RF_CAPTION, x, y, st->detail, MIST, 0); y += 24; }
    y += 40;

    // status card
    int cy = y, pad = 36;
    char line[160], sub[160];
    unsigned dot = 0;            // status dot colour (0 = none)
    int show_bar = 0, busy = 0, pm = st->permille;
    const char *ver = st->version[0] ? st->version : "";
    const char *store = st->store[0] ? st->store : "the store";
    sub[0] = 0;
    switch (st->dl) {
    case RECOVERY_DL_OFFLINE:
        snprintf(line, sizeof line, "Waiting for the network");
        snprintf(sub, sizeof sub, st->offer_wifi ? "Connect an Ethernet cable or set up Wi-Fi. The latest dashboard downloads automatically once you're online."
                                                 : "Connect an Ethernet cable. The latest dashboard downloads automatically once you're online.");
        dot = C_WARNING; busy = 1; break;
    case RECOVERY_DL_CHECKING:
        snprintf(line, sizeof line, "Checking %s for the latest dashboard", store);
        dot = RASP_LIGHT; busy = 1; break;
    case RECOVERY_DL_DOWNLOADING: {
        snprintf(line, sizeof line, "Downloading dashboard%s%s from %s", ver[0] ? " " : "", ver, store);
        char a[24], b[24];
        fmt_mb(a, sizeof a, st->bytes);
        if (st->total) { fmt_mb(b, sizeof b, st->total); snprintf(sub, sizeof sub, "%d%% \xB7 %s of %s", pm / 10, a, b); }
        else if (st->bytes) snprintf(sub, sizeof sub, "%d%% \xB7 %s", pm / 10, a);
        else snprintf(sub, sizeof sub, "%d%%", pm / 10);
        dot = RASP_LIGHT; show_bar = 1; break;
    }
    case RECOVERY_DL_INSTALLING:
        snprintf(line, sizeof line, "Installing dashboard%s%s", ver[0] ? " " : "", ver);
        snprintf(sub, sizeof sub, "Checking files and copying them to the system drive");
        dot = RASP_LIGHT; show_bar = 1; break;
    case RECOVERY_DL_DONE:
        snprintf(line, sizeof line, "Dashboard%s%s is installed", ver[0] ? " " : "", ver);
        snprintf(sub, sizeof sub, "Starting it now");
        dot = C_SUCCESS; show_bar = 1; pm = 1000; break;
    case RECOVERY_DL_FAILED:
        snprintf(line, sizeof line, "The download didn't finish");
        snprintf(sub, sizeof sub, "%s", st->error[0] ? st->error : "Something went wrong. Try again.");
        dot = C_ERROR; break;
    default:
        if (st->status[0]) {
            snprintf(line, sizeof line, "%s", st->status);
            snprintf(sub, sizeof sub, "%s", st->status_sub);
        } else {
            snprintf(line, sizeof line, "No store is set up to install from");
            snprintf(sub, sizeof sub, "Use remote tools on a PC to install a dashboard.");
        }
        break;
    }
    int by = cy + pad + RF_LABEL.line + 22, sy = by + (show_bar || busy ? 30 : 0);
    int ch = (sub[0] ? (g_dry = 1, para(&RF_BODY, x + pad, sy, COL_W - 2 * pad, 34, sub, MIST)) : by + 12) + pad - 4 - cy;
    g_dry = 0;
    rrect(x, cy, COL_W, ch, 24, CARBON);
    int tx = x + pad;
    if (dot) { rrect(tx, cy + pad + (RF_LABEL.line - 14) / 2, 14, 14, 7, dot); tx += 28; }
    text(&RF_LABEL, tx, cy + pad, line, WHITE, 0);
    if (show_bar) bar(x + pad, by, COL_W - 2 * pad, 12, pm);
    else if (busy) bar_busy(x + pad, by, COL_W - 2 * pad, 12, t);
    if (sub[0]) para(&RF_BODY, x + pad, sy, COL_W - 2 * pad, 34, sub, MIST);
    y = cy + ch + 48;

    // buttons
    int bx = x;
    for (int i = 0; i < nb; i++) {
        const char *lab = "Restart";
        char prev[64];
        if (ids[i] == RECOVERY_ACT_RETRY) lab = st->dl == RECOVERY_DL_FAILED ? "Try again" : "Reinstall dashboard";
        else if (ids[i] == RECOVERY_ACT_BUILTIN) lab = "Open the built-in dashboard";
        else if (ids[i] == RECOVERY_ACT_WIFI) lab = "Set up Wi-Fi";
        else if (ids[i] == RECOVERY_ACT_PREVIOUS_OS) lab = "Start the previous system";
        else if (ids[i] == RECOVERY_ACT_DEVMODE) lab = rr_cached.enabled ? "Turn developer mode off" : "Turn developer mode on";
        else if (ids[i] == RECOVERY_ACT_PREVIOUS) { snprintf(prev, sizeof prev, "Try previous version (%s)", st->previous); lab = prev; }
        if (bx > x && bx + text_w(&RF_LABEL, lab, 0) + 2 * 36 > x + COL_W) { bx = x; y += BTN_H + 20; }   // wrap
        bx += button(bx, y, lab, i == 0, i == focus) + 24;
    }

    // remote tools card (bottom of the column)
    struct pin_remote_info ri;
    memset(&ri, 0, sizeof ri);
    if (recovery_remote_info && (t - rr_cached_t >= 1000 || t < rr_cached_t)) { recovery_remote_info(&rr_cached); rr_cached_t = t; }
    if (recovery_remote_info) ri = rr_cached;
    int ry = (int)height - SAFE_Y - 40 - 132;
    rrect(x, ry, COL_W, 132, 24, CARBON);
    text(&RF_CAPTION, x + pad, ry + 28, "DEVELOPER MODE", RASP_LIGHT, 3);
    if (ri.enabled && ri.pairing_code[0]) {
        int ex = text(&RF_TITLE, x + pad, ry + 54, ri.pairing_code, WHITE, 4);
        char s[96];
        if (ri.ip[0]) snprintf(s, sizeof s, "Pair code \xB7 console at %s:%d", ri.ip, ri.port ? ri.port : 7800);
        else snprintf(s, sizeof s, "Pair code \xB7 waiting for an IP address");
        text(&RF_BODY, ex + 28, ry + 54 + (RF_TITLE.ascent - RF_BODY.ascent) - 4, s, MIST, 0);
    } else if (ri.enabled) {
        char s[96];
        snprintf(s, sizeof s, "On \xB7 console at %s:%d", ri.ip[0] ? ri.ip : "(no IP yet)", ri.port ? ri.port : 7800);
        text(&RF_BODY, x + pad, ry + 64, s, WHITE, 0);
    } else {
        char s[128];
        snprintf(s, sizeof s, "Off \xB7 developer mode is off (the button above, or Settings \xB7 System)%s%s",
                 ri.ip[0] ? " \xB7 IP " : "", ri.ip);
        text(&RF_BODY, x + pad, ry + 64, s, MIST, 0);
    }

    // hint bar
    {
        const char *h = nb > 1 ? "Left / Right  choose     OK  select" : "OK  select";
        text(&RF_CAPTION, (int)width - SAFE_X - text_w(&RF_CAPTION, h, 0), (int)height - SAFE_Y - 18, h, MIST, 0);
    }
    g_alpha = 255;
    return act;
}

// ---- the boot flow's hook (sysboot.c, agent E) ---------------------------
#include "sysboot.h"
#if defined(SYSREC_RETRY)     // sysboot.h with the recovery hook (agent E)
#include "boot_motion.h"
#include "storage.h"
#include "hvs.h"
#include "kernel.h"
#include "dbg.h"
#include "pin_abi.h"
void storage_kernel_frame(void);
#include "sysdrive.h"
#if USE_AUDIO
#include "audio.h"
#endif
#include "../net/net.h"
void net_kernel_frame(void);
void net_kernel_idle(void);
void wifi_kernel_frame(void);         // wifi.c (a stub without Wi-Fi)
#ifndef USE_UI2
#define USE_UI2 0
#endif
#include "sysui.h"

static recovery_state_t rs;
static uint64_t rec_t0;
static unsigned rec_keys;

static long rec_ms(void) { return (long)((read_cntpct() - rec_t0) * 1000ULL / read_cntfrq()); }

// Paint first, without waiting on a storage/network callback. Recovery gets a
// real latched frame and replaces the firmware's old boot backing immediately.
static int rec_draw(unsigned keys, int idle)
{
    fb_begin_frame();
    int act=recovery_frame(rec_ms(),keys,&rs);
    dbg_draw();
    if(idle)net_kernel_idle();
    fb_present();
    return act;
}

// One frame of the screen with the kernel's housekeeping around it (the
// kernel main loop isn't running yet: sysboot_run() is called before it).
static int rec_frame(void)
{
#ifdef BOOT_WATCHDOG
    pi_watchdog_arm(15 << 16);
#endif
    kbd_poll(&rec_keys);
#if USE_AUDIO
    audio_pump();
#endif
    storage_kernel_frame();
    sysdrive_kernel_frame();
    appthreads_boot_probe(); // test-only, after the game card is mounted
    sysboot_frame();             // write queue users, the previous boot's log -> system/logs/
    net_kernel_frame();
    // Wi-Fi bring-up and join-at-boot (system/wifi.json): with no cable and
    // a broken dashboard this is the only way in (pinctl over Wi-Fi).
    wifi_kernel_frame();
    unsigned keys = rec_keys;
    if (sysui_active()) { sysui_overlay_frame(); keys = 0; }   // the Wi-Fi panel has the input
    return rec_draw(keys,1);
}

static int rec_online(void)
{
    struct net_status ns;
    net_status(&ns);
    return ns.has_ip;
}

static void rec_progress(int pct, void *ctx)
{
    (void)ctx;
    rs.dl = RECOVERY_DL_DOWNLOADING;
    rs.permille = pct * 10;
    rec_frame();                 // keys are ignored while it downloads
}

static void rec_hold(long ms)    // keep drawing for a moment (DONE, errors)
{
    long end = rec_ms() + ms;
    while (rec_ms() < end) rec_frame();
}

int recovery_run(const sysboot_recovery_t *rc)
{
    boot_motion_cancel();
    storage_set_busy_hook(0);
    hvs_begin_recovery();
    memset(&rs, 0, sizeof rs);
    rec_t0 = read_cntpct();
    const char *id = rc->shell_id[0] ? rc->shell_id : "org.pinstant.dashboard";
    int autodl = 1;
    switch (rc->reason) {
    case SYSREC_NO_DRIVE: rs.reason = RECOVERY_NO_DRIVE; autodl = 0;
        snprintf(rs.status, sizeof rs.status, "Nothing to install to");
        snprintf(rs.status_sub, sizeof rs.status_sub, "The dashboard installs onto the system drive once it's plugged in.");
        break;
    case SYSREC_NO_CONFIG:
    case SYSREC_NOT_INSTALLED: rs.reason = RECOVERY_NO_DASHBOARD; break;
    case SYSREC_VERIFY_FAILED: rs.reason = RECOVERY_CHECKSUM; break;
    case SYSREC_CRASHED: rs.reason = RECOVERY_CRASHED; break;
    case SYSREC_USER: rs.reason = RECOVERY_USER; autodl = 0; rs.offer_install = 1;
        snprintf(rs.status, sizeof rs.status, "Ready");
        snprintf(rs.status_sub, sizeof rs.status_sub, "Reinstall downloads the latest dashboard from the store and replaces the installed one.");
        break;
    default: rs.reason = RECOVERY_START_FAILED; break;
    }
    if (rc->failed_version >= 0) snprintf(rs.detail, sizeof rs.detail, "%s %ld \xB7 %s", id, rc->failed_version, rc->detail);
    else snprintf(rs.detail, sizeof rs.detail, "%s", rc->detail);
    if (rc->n_prev > 0) snprintf(rs.previous, sizeof rs.previous, "%ld", rc->prev[0]);
    rs.builtin = USE_UI2;        // the kernel still carries the dashboard (until 3a step 3)
    rs.offer_wifi = 1;
    int wifi_auto = 0;           // opened the Wi-Fi panel by itself once (no Ethernet link)
    snprintf(rs.store, sizeof rs.store, "pinstant");
    dbg_log("recovery: screen up");
    (void)rec_draw(0,0);
    if (!sysboot_is_tryboot()) sysboot_previous_os(rs.previous_os, sizeof rs.previous_os);

    uint64_t next_try = 0;       // ms: next automatic install attempt
    uint32_t drv_gen = sysdrive_generation();
    for (;;) {
        long now = rec_ms();
        // a system drive plugged in (or re-mounted) while this screen is up:
        // pick a dashboard again (agent E)
        if (rc->reason == SYSREC_NO_DRIVE && sysdrive_mounted()) {
            sysboot_log("recovery: system drive plugged in: trying again");
            return SYSREC_RETRY;
        }
        if (rc->reason != SYSREC_NO_DRIVE && sysdrive_generation() != drv_gen) {
            drv_gen = sysdrive_generation();
            if (sysdrive_mounted()) { sysboot_log("recovery: system drive re-mounted: trying again"); return SYSREC_RETRY; }
        }
        if (autodl && rs.dl != RECOVERY_DL_FAILED && (uint64_t)now >= next_try) {
            if (!rec_online()) rs.dl = RECOVERY_DL_OFFLINE;
            else {
                rs.dl = RECOVERY_DL_CHECKING;
                rec_frame();
                int r = sysboot_install_latest(id, rec_progress, 0);
                sysboot_log("recovery: install latest %s: %d", id, r);
                if (r == 0) {
                    rs.dl = RECOVERY_DL_DONE;
                    rec_hold(1500);
                    return SYSREC_RETRY;
                }
                if (r == PIN_E_NOTCONN) { rs.dl = RECOVERY_DL_OFFLINE; next_try = (uint64_t)now + 5000; }
                else {
                    rs.dl = RECOVERY_DL_FAILED;
                    if (r == PIN_E_NOSYS) snprintf(rs.error, sizeof rs.error, "This console can't install from the store yet. Use remote tools on a PC.");
                    else if (r == PIN_E_NOSPC) snprintf(rs.error, sizeof rs.error, "The system drive is full.");
                    else snprintf(rs.error, sizeof rs.error, "Something went wrong (error %d). Try again.", r);
                }
            }
        }
        if (!wifi_auto && rs.dl == RECOVERY_DL_OFFLINE && now > 1500) {   // no cable: straight to Wi-Fi
            struct net_status ns;
            net_status(&ns);
            wifi_auto = 1;
            if (!ns.link && !sysui_active()) { sysboot_log("recovery: no Ethernet link: Wi-Fi setup"); sysui_overlay_open(SYSUI_PAGE_WIFI); }
        }
        switch (rec_frame()) {
        case RECOVERY_ACT_WIFI:
            if (!sysui_active()) sysui_overlay_open(SYSUI_PAGE_WIFI);
            break;
        case RECOVERY_ACT_RETRY:
            autodl = 1; next_try = 0; rs.error[0] = 0;
            rs.dl = RECOVERY_DL_IDLE; rs.offer_install = 0;
            break;
        case RECOVERY_ACT_PREVIOUS:
            if (sysboot_use_version(id, rc->prev[0]) == 0) return SYSREC_RETRY;
            rs.dl = RECOVERY_DL_FAILED; autodl = 0;
            snprintf(rs.error, sizeof rs.error, "Couldn't switch to version %ld: the system drive didn't accept the change.", rc->prev[0]);
            break;
        case RECOVERY_ACT_PREVIOUS_OS:
            sysboot_try_previous_os();               // no return on success
            rs.dl = RECOVERY_DL_FAILED; autodl = 0;
            snprintf(rs.error, sizeof rs.error, "Couldn't start the previous system: the system drive didn't accept the change.");
            rs.previous_os[0] = 0;
            break;
        case RECOVERY_ACT_BUILTIN:
            sysboot_log("recovery: built-in dashboard");
            return SYSREC_GIVE_UP;
        case RECOVERY_ACT_RESTART:
            sysboot_log("recovery: restart");
            pi_reboot();
            break;
        }
    }
}
#endif /* SYSREC_RETRY */
