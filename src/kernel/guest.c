// guest.c - modal apps and microapps over the dashboard / mini-dash. See
// guest.h and docs/modal-apps.md. GPL-2.0-or-later.
//
// The fast paths:
//   - Launch: the dashboard's app_launch() call itself loads the app into
//     SLOT_SAVER and switches to it (loader_run_guest). Nothing is unloaded,
//     no shell restart: the cost is reading one small ELF plus the app's
//     first frame.
//   - Quit: the window lives on its own HVS layer above the frozen
//     dashboard frame. Taking it off is one display-list rewrite latched at
//     the next vblank, done before the app's teardown (guest_hide from
//     loader_run_prog, or guest_home for Home). The dashboard's pause point
//     returns right after the teardown.
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "guest.h"
#include "../lib/json.h"

// ======================================================= pure part ======

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (lc((unsigned char)*a) != lc((unsigned char)*b)) return 0;
    return *a == *b;
}

int guest_presentation(int type, const char *s)
{
    if (type != 3 || !s) return GUEST_FULL;
    if (ieq(s, "modal")) return GUEST_MODAL;
    if (ieq(s, "micro")) return GUEST_MICRO;
    return GUEST_FULL;
}

static uint32_t mix(uint32_t a, uint32_t b, int t256)      // a -> b by t/256, RGB
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        int ca = (a >> s) & 255, cb = (b >> s) & 255;
        o |= (uint32_t)(ca + (cb - ca) * t256 / 256) << s;
    }
    return o;
}
static int luma(uint32_t c)                                // 0..255
{
    return (int)((((c >> 16) & 255) * 54 + ((c >> 8) & 255) * 183 + (c & 255) * 19) >> 8);
}

void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t)
{
    memset(t, 0, sizeof *t);
    t->size = sizeof *t;
    t->mode = mode == GUEST_THEME_LIGHT ? GUEST_THEME_LIGHT : GUEST_THEME_DARK;
    accent &= 0xFFFFFF;
    uint32_t *c = t->color;
    if (t->mode == GUEST_THEME_DARK) {      // src/ui/ui_tokens.h: Carbon / Graphite / Slate / Mist
        c[GTC_BG] = 0x17141C; c[GTC_SURFACE] = 0x25212B; c[GTC_RAISED] = 0x39333F;
        c[GTC_LINE] = 0x4A4351; c[GTC_TEXT] = 0xF5F2F7; c[GTC_TEXT_DIM] = 0xB8B2C0;
        c[GTC_ACCENT] = accent;
        c[GTC_ACCENT_HI] = mix(accent, 0xFFFFFF, 72);
        c[GTC_ACCENT_LO] = mix(accent, 0x000000, 90);
        c[GTC_FOCUS_GAP] = 0x0D0B10;
        c[GTC_SCRIM] = 0x99000000u;             // 60 %
    } else {
        c[GTC_BG] = 0xF7F5F9; c[GTC_SURFACE] = 0xFFFFFF; c[GTC_RAISED] = 0xEBE7EF;
        c[GTC_LINE] = 0xD6D0DC; c[GTC_TEXT] = 0x17141C; c[GTC_TEXT_DIM] = 0x5D5666;
        c[GTC_ACCENT] = luma(accent) > 170 ? mix(accent, 0x000000, 80) : accent;   // stays readable on white
        c[GTC_ACCENT_HI] = mix(c[GTC_ACCENT], 0x000000, 40);
        c[GTC_ACCENT_LO] = mix(c[GTC_ACCENT], 0x000000, 100);
        c[GTC_FOCUS_GAP] = 0xFFFFFF;
        c[GTC_SCRIM] = 0x66000000u;             // 40 %
    }
    c[GTC_ON_ACCENT] = luma(c[GTC_ACCENT]) > 160 ? 0x0D0B10 : 0xFFFFFF;
    c[GTC_SUCCESS] = 0x48C78E; c[GTC_WARNING] = 0xF2B84B; c[GTC_ERROR] = 0xF06464; c[GTC_INFO] = 0x65A9EF;
    for (int i = 0; i < GTC_COUNT; i++) if (i != GTC_SCRIM) c[i] |= 0xFF000000u;
    t->radius = 16;
    t->focus_ring = 3;
    t->text_scale = 100;
    snprintf(t->font, sizeof t->font, "%s", "Plus Jakarta Sans");
}

static int hexval(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    ch = lc(ch);
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
}

// A saved "glass_blur" (the dashboard's blur_migrate): on the blur scale a
// multiple of 3 up to 30; anything else is from before (0..100 in tens):
// new % = min(100, round(old / 30 * 100) to tens), on the blur scale.
static int64_t blur_migrate(int64_t v)
{
    const int64_t m = GUEST_THEME_GLASS_BLUR_MAX;
    if (v <= 0) return 0;
    if (v <= m && v % 3 == 0) return v;
    int64_t pct = (v * 100 + m * 5) / (m * 10) * 10;
    if (pct > 100) pct = 100;
    return pct * m / 100;
}

static void parse_theme(const char *js, size_t n, struct guest_theme *t, int *pct)
{
    int64_t exact = -1;
    // Glass: the dashboard's default is on, blurred 80% (its ui.c theme_load).
    uint32_t mode = GUEST_THEME_DARK, accent = GUEST_ACCENT_DEFAULT, flags = GUEST_THEME_GLASS;
    int64_t scale = 100, blur = GUEST_THEME_GLASS_BLUR_DEFAULT, dim = GUEST_THEME_GLASS_DIM_DEFAULT;
    if (js && n) {
        json_tok_t tk[96];
        int nt = json_parse(js, n, tk, 96);
        if (nt > 0 && tk[0].type == JSON_OBJ) {
            char s[16];
            if (json_get_str(js, tk, nt, 0, "mode", s, sizeof s) >= 0 && ieq(s, "light")) mode = GUEST_THEME_LIGHT;
            if (json_get_str(js, tk, nt, 0, "accent", s, sizeof s) >= 0 && s[0] == '#' && strlen(s) == 7) {
                uint32_t v = 0;
                int ok = 1;
                for (int i = 1; i < 7; i++) { int h = hexval((unsigned char)s[i]); if (h < 0) ok = 0; v = v << 4 | (uint32_t)(h & 15); }
                if (ok) accent = v;
            }
            int64_t v;
            if (json_get_int(js, tk, nt, 0, "text_scale", &v) == 0 && v >= 75 && v <= 200) scale = v;
            int rm = json_obj_get(js, tk, nt, 0, "reduce_motion");
            int on = 0;
            if (rm >= 0 && json_bool(js, &tk[rm], &on) == 0 && on) flags |= GUEST_THEME_REDUCE_MOTION;
            // "glass": "off" | "simple" (older files: blur 0) | "blur" (the most); "glass_blur" (blur_migrate) wins
            if (json_get_str(js, tk, nt, 0, "glass", s, sizeof s) >= 0) {
                if (ieq(s, "off")) flags &= ~GUEST_THEME_GLASS;
                else if (ieq(s, "simple")) blur = 0;
                else if (ieq(s, "blur")) blur = GUEST_THEME_GLASS_BLUR_MAX;
            }
            if (json_get_int(js, tk, nt, 0, "glass_blur", &v) == 0) blur = blur_migrate(v);
            if (json_get_int(js, tk, nt, 0, "glass_blur_pct", &v) == 0 && v >= 0 && v <= 100 &&
                (v ? 3 * ((v < 5 ? 10 : v + 5) / 10) : 0) == blur) exact = v;
            // "glass_dim" 50..100 in fives (the dashboard's look_dim)
            if (json_get_int(js, tk, nt, 0, "glass_dim", &v) == 0) dim = v < 50 ? 50 : v > 100 ? 100 : v / 5 * 5;
        }
    }
    guest_theme_derive(mode, accent, t);
    t->text_scale = (uint32_t)scale;
    t->flags = flags;
    t->glass_blur = flags & GUEST_THEME_GLASS ? (uint32_t)blur : 0;
    t->glass_dim = (uint32_t)dim;
    if (pct) *pct = t->glass_blur ? (exact < 0 ? (int)blur * 100 / GUEST_THEME_GLASS_BLUR_MAX : (int)exact) : 0;
}

void guest_theme_from_json(const char *js, size_t n, struct guest_theme *t)
{
    parse_theme(js, n, t, 0);
}

int guest_place(unsigned sw, unsigned sh, unsigned w, unsigned h, int dst_x, int dst_y,
                unsigned dst_w, unsigned dst_h, int *x, int *y)
{
    if (!w || !h || w > sw || h > sh) return -1;
    int px = (int)(sw - w) / 2, py = (int)(sh - h) / 2;
    if (dst_w || dst_h) { px = dst_x; py = dst_y; }
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > (int)(sw - w)) px = (int)(sw - w);
    if (py > (int)(sh - h)) py = (int)(sh - h);
    *x = px & ~1;                           // even x: the HVS likes it, and it's invisible
    *y = py;
    return 0;
}

int guest_tab_place(const struct guest_tab *t, unsigned w, unsigned h, int *x, int *y,
                    unsigned *cx, unsigned *cy, unsigned *cw, unsigned *ch)
{
    if (!t || !w || !h || !t->w || !t->h) return -1;
    *cw = w < t->w ? w : t->w;
    *ch = h < t->h ? h : t->h;
    *cx = (w - *cw) / 2;
    *cy = (h - *ch) / 2;
    *x = (t->x + (int)(t->w - *cw) / 2) & ~1;   // even x, as guest_place
    *y = t->y + (int)(t->h - *ch) / 2;
    return 0;
}

int guest_tab_args(char *out, size_t n, const struct guest_tab *t)
{
    int r = snprintf(out, n, "tab=%s w=%u h=%u", t->id, t->w, t->h);
    return r < 0 || (size_t)r >= n ? -1 : 0;
}

int guest_badge_put(struct guest_badge *tab, int n, const char *id, uint32_t count, const char *text)
{
    if (!id || !id[0]) return -1;
    int set = count || (text && text[0]), free_i = -1;
    for (int i = 0; i < n; i++) {
        if (tab[i].id[0] && !strcmp(tab[i].id, id)) {
            if (!set) { memset(&tab[i], 0, sizeof tab[i]); return 0; }
            free_i = i;
            break;
        }
        if (!tab[i].id[0] && free_i < 0) free_i = i;
    }
    if (!set) return 0;
    if (free_i < 0) return -1;
    struct guest_badge *b = &tab[free_i];
    snprintf(b->id, sizeof b->id, "%s", id);
    b->count = count;
    snprintf(b->text, sizeof b->text, "%s", text ? text : "");
    return 0;
}

const struct guest_badge *guest_badge_find(const struct guest_badge *tab, int n, const char *id)
{
    for (int i = 0; i < n; i++) if (tab[i].id[0] && !strcmp(tab[i].id, id)) return &tab[i];
    return 0;
}

// ===================================================== kernel part ======
#ifndef GUEST_HOST
#include <stdlib.h>
#include "pin_abi.h"
#include "loader.h"
#include "loader_int.h"
#include "appthreads.h"
#include "kernel.h"
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "hvs.h"
#include "scene.h"
#include "sysui.h"
#include "scrsave.h"
#include "bgsched.h"
#include "social.h"
#include "inputhint.h"
#include "pin_dynres_abi.h"
#include "toast.h"
#include "vinput.h"
#include "pointer.h"
#include "guide_ov.h"            // GDO1 (docs/guide-overlay.md)
#include "osk_ov.h"              // OSK1 (docs/on-screen-keyboard.md)
#if USE_AUDIO
#include "audio.h"
#endif
#include "sysdrive.h"
#include "wifi.h"
#include "sysui_glass.h"          // docs/modal-apps.md "Window glass"
#include "fb.h"                   // dcache_clean_range

#include "perfboot.h"
#define THEME_CFG SYS_DRV "/system/config/theme.json"

#ifdef PIN_LAUNCH_MODAL
#define LAUNCH_MODAL PIN_LAUNCH_MODAL
#define LAUNCH_MICRO PIN_LAUNCH_MICRO
#else
#define LAUNCH_MODAL 7                  // proposal (docs/modal-apps-abi.patch)
#define LAUNCH_MICRO 8
#endif
#define HOME_GRACE_MS 500               // Home: the app may save this long (its window is already gone)

extern struct prog progs[];               // loader.c

static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

static struct {
    struct prog *tab_owner;             // also set for a synchronous panel over the dashboard
    struct prog *panel_host;
    struct prog *modal, *micro;         // running guests (modal in SLOT_SAVER)
    int hidden_modal, hidden_micro;     // window already off (quitting)
    struct guest_theme theme;
    int theme_read, blur_pct;
    uint32_t theme_seen,theme_drive;
    struct guest_badge badges[GUEST_BADGES];
    // timing for the log (docs/modal-apps.md "Measuring")
    uint64_t t_launch_us, t_first_us, t_quit_us, t_hidden_us;
    int first_seen;
    // micro_notify_at: the kernel raises a badge at a time, no app code runs
    struct { char id[65]; uint64_t at_us; char text[40]; } alarm[GUEST_BADGES];
    uint64_t next_alarm_us;             // 0 = none (one compare per pause point)
    // docs/minidash-tabs.md: the microapp in its mini-dash tab
    struct guest_tab tab;
    int tab_on;                         // G.micro runs in a tab
    int tab_visible, media_browser;
    unsigned body_h;                    // live usable height inside the allocated tab plane
    int parked;                         // ... paused at its pause point; the mini-dash has the input
    int tab_close;                      // Home closed it: the mini-dash closes too
    int tab_full;                       // it asked to open full: it opens again, plain
    char tab_app[65];
    const void *last_px;                // its last window (shown again while parked on its tab)
    unsigned last_w, last_h, last_pitch;
    int last_argb;
    int no_glass_modal, no_glass_micro; // docs/modal-apps.md "Window glass": the manifest's "window_glass": false
} G;

// ---- the glass under a guest window (docs/modal-apps.md "Window glass") -------------------
// Drawn by the OS, once, when the window first shows (or moves / resizes):
// what is on screen behind it (the planes below it, not the window, its
// scrim, toasts or the cards on top) at 1/8 size, blurred by the theme's
// Glass blur, tinted with the theme's background and darkened by Glass dim,
// scaled up and cut to the window's rounded rectangle (pinui's
// pui_window_frame radius). The HVS shows it between the scrim and the
// window; an ARGB window that draws its background translucent or clear
// shows it through. A frozen frame: what is behind holds still under a
// modal window anyway (a paused game, the dashboard under a dialog).
#ifdef HOST
static uint32_t __attribute__((aligned(64))) glass_mem[1920 * 1080];
#define glass_px glass_mem
#else
// PLATFORM_PLAN.md 1a: 0x2D20_0000..0x2D9F_FFFF (8 MB): one 1920x1080 ARGB buffer
#define GUEST_GLASS_MEM_ADDR 0x2D200000UL
#define GUEST_GLASS_MEM_BYTES 0x00800000UL
#define glass_px ((uint32_t *)GUEST_GLASS_MEM_ADDR)
_Static_assert(1920u * 1080u * 4u <= GUEST_GLASS_MEM_BYTES, "the guest glass range holds a full-screen window");
#endif
static struct { int on, x, y, w, h; uint32_t built; } GL;

static void glass_off(void)
{
    if (!GL.on) return;
    GL.on = 0;
    hvs_set_guest_backdrop(0, 0, 0, 0, 0, 0);
}
// the theme says glass and the app didn't turn it off
static int glass_wanted(const struct prog *p)
{
    if (!(G.theme.flags & GUEST_THEME_GLASS)) return 0;
    return p == G.micro ? !G.no_glass_micro : p == G.modal ? !G.no_glass_modal : 0;
}
// theme_get's flag for the caller: a guest window (or a microapp in its tab, over the mini-dash's glass)
static uint32_t window_glass_flag(void)
{
    return cur && (cur == G.modal || cur == G.micro) && glass_wanted(cur) ? GUEST_THEME_WINDOW_GLASS : 0;
}

static void glass_build(int x, int y, int w, int h, unsigned sw, unsigned sh)
{
    glass_off();                            // not in its own capture; not scanned while rewritten
    if (w <= 0 || h <= 0 || (unsigned)w > 1920 || (unsigned)h > 1080 || (size_t)w * h > 1920u * 1080u) return;
    struct sg_plane sp[SCENE_MAX];
    int n = scene_below(SCENE_GUEST, sp);
    uint64_t t0 = us_now();
    int light = G.theme.mode == GUEST_THEME_LIGHT, r = (int)G.theme.radius * 3 / 2;
    uint32_t tint = G.theme.color[GTC_BG] & 0xFFFFFFu;
    // (nothing behind: black, tinted, as Simple glass over nothing)
    if (sg_build_window(sp, n, (int)sw, (int)sh, x, y, w, h, r, guest_blur_pct(&G.theme), tint, light,
                        (int)G.theme.glass_dim, glass_px, w)) {
        sg_fill_window(w, h, r, 0xFF000000u | tint, glass_px, w);   // no memory for the small copy: plain
        st_log("guest: window glass: plain (no memory)");
    } else st_log("guest: window glass %dx%d at %d,%d from %d planes, blur %u dim %u, %u us", w, h, x, y, n,
                  (unsigned)G.theme.glass_blur, (unsigned)G.theme.glass_dim, (unsigned)(us_now() - t0));
    dcache_clean_range(glass_px, (size_t)w * h * 4);
    hvs_set_guest_backdrop(glass_px, (unsigned)w, (unsigned)h, (unsigned)w * 4, x, y);
    GL.on = 1; GL.x = x; GL.y = y; GL.w = w; GL.h = h; GL.built++;
}

// mini-dash toast for a fired alarm, if sysui (agent G) offers one
void sysui_notify(const char *app_id, const char *text) __attribute__((weak));
void sysui_tab_from_app(int dt) __attribute__((weak));     // sysui.c: change tab, the strip has the input
void sysui_tab_first_frame(void) __attribute__((weak));     // sysui.c: the loading card goes

static uint32_t theme_generation=1;
void guest_theme_path_changed(const char *path)
{
    if(path&&ieq(path,THEME_CFG))__atomic_add_fetch(&theme_generation,1,__ATOMIC_RELEASE);
    games_path_changed(path);
    perfboot_path_changed(path);   // system/config/perf.json (docs/performance.md)
}
static int theme_stale(void)
{
    return !G.theme_read||G.theme_seen!=__atomic_load_n(&theme_generation,__ATOMIC_ACQUIRE)||G.theme_drive!=sysdrive_generation();
}
static void theme_load(void)
{
    uint32_t seen=__atomic_load_n(&theme_generation,__ATOMIC_ACQUIRE),drive=sysdrive_generation();
    size_t n = 0;
    char *js = st_read_file(THEME_CFG, 8192, &n);
    parse_theme(js, js ? n : 0, &G.theme, &G.blur_pct);
    free(js);
    G.theme_read = 1;G.theme_seen=seen;G.theme_drive=drive;
}

static int is_guest(struct prog *p) { return p && ((p == G.modal) || (p == G.micro)); }
int guest_owns_window(struct prog *p) { return is_guest(p); }

// ---- dashboard idle work: background apps, icons for toasts ----------------
static uint64_t next_idle_us;
static void shell_idle(struct prog *shell)
{
    bgsched_shell_frame(shell);
    uint64_t now = us_now();
    if (now < next_idle_us) return;
    next_idle_us = now + 1000000;                       // one icon a second at most (a PNG decode)
    for (int i = 0; i < games_all_count(); i++) {
        game_info_t gi;
        int type = 0;
        if (games_internal(i, &gi, 0, &type, 0) || guest_presentation(type, gi.presentation) != GUEST_MICRO) continue;
        toast_warm_icon(gi.id);                         // no-op once cached
    }
}

// ---- the ABI table for guests: rc7 + the rc8 entries ---------------------------
static struct { struct pin_abi t; void *ext[ABI_EXT_N]; } gtab;
_Static_assert(sizeof gtab == 16 + 8 * 152, "rc7 + extensions: 152 entries");
static int gtab_ready;
static long g_denied(void) { return PIN_E_ACCES; }
static long g_nosys(void) { return PIN_E_NOSYS; }
static int g_req_quit(uint32_t f) { return loader_app_request_quit(cur, f); }
static int g_req_suspend(uint32_t f) { return loader_app_request_suspend(cur, f); }
static int g_theme(void *t) { return guest_abi_theme_get(t); }
static int g_toast(const void *t) { return toast_abi(cur, t); }
const void *guest_get_abi(uint32_t major, uint32_t min_size)
{
    if (major == PIN_THREADS_ABI)
        return cur && cur->slot == SLOT_SAVER && appthreads_foreground() == cur ?
            appthreads_table(min_size) : 0;
    if (major == PIN_SOCIAL_ABI) return social_abi_table(min_size);   // microapps (the Social app publishes; docs/social.md)
    if (major == PIN_GUIDE_ABI) return guide_abi_table(min_size);   // microapps pin guides (docs/guide-overlay.md)
    if (major == PIN_HINTS_ABI) return inputhint_abi_table(min_size);   // control hints (docs/control-hints.md)
    if (major == PIN_OSK_ABI) return osk_abi_table(min_size);           // the on-screen keyboard (docs/on-screen-keyboard.md)
    if (major == PIN_DYNRES_ABI)   // a screensaver's dynamic-resolution report and GPU time (docs/dynamic-resolution.md)
        return cur && cur->slot == SLOT_SAVER ? abi_get_abi(major, min_size) : 0;
    if (major != 1 || min_size > sizeof gtab) return 0;
    if (!gtab_ready) {
        const struct pin_abi *full = abi_get_table(1, sizeof(struct pin_abi));
        memcpy(&gtab.t, full, sizeof gtab.t);
        gtab.t.size = sizeof gtab;
        for (int i = 0; i < ABI_EXT_N; i++) gtab.ext[i] = (void *)g_denied;   // (old header) screensaver_run/inhibit, route_take: shells only
        gtab.ext[EXT_THEME] = (void *)g_theme;
        gtab.ext[EXT_BADGE] = (void *)guest_abi_micro_badge;
        gtab.ext[EXT_NOTIFY_AT] = (void *)guest_abi_micro_notify_at;
        gtab.ext[EXT_TOAST] = (void *)g_toast;          // micro_background: background instances only
        gtab.ext[EXT_VIN_CREATE] = (void *)vinput_abi_create;   // "input.inject" checked inside
        gtab.ext[EXT_VIN_PUSH] = (void *)vinput_abi_push;
        gtab.ext[EXT_VIN_RELEASE] = (void *)vinput_abi_release;
        gtab.ext[EXT_VIN_DESTROY] = (void *)vinput_abi_destroy;
        gtab.ext[EXT_REQ_QUIT] = (void *)g_req_quit;          // 108, 109: modal apps and microapps may ask
        gtab.ext[EXT_REQ_SUSPEND] = (void *)g_req_suspend;
        gtab.ext[EXT_LOADING] = (void *)g_nosys;             // 110: the app watcher isn't in yet
        gtab.ext[EXT_SUSPEND_CARD] = (void *)g_denied;       // 111: no suspend to card for guests
        gtab.ext[EXT_PTR_SHOW] = (void *)pointer_abi_show;   // 112..115: the OS pointer
        gtab.ext[EXT_PTR_SET_POS] = (void *)pointer_abi_set_pos;
        gtab.ext[EXT_PTR_GET] = (void *)pointer_abi_get;
        gtab.ext[EXT_PTR_CONFIG] = (void *)pointer_abi_config;
        for (int i = 0; i < 5; i++) gtab.ext[EXT_MEDIA0 + i] = ABI_FULL_EXT(full, 141 + i);   // agent H: media session (a player's UI)
        gtab.ext[EXT_GROUP] = ABI_FULL_EXT(full, 149);
        gtab.ext[EXT_PLAYER] = ABI_FULL_EXT(full, 150); // wrapper requires the active foreground guest
        gtab.ext[EXT_AUDIO_VIZ] = ABI_FULL_EXT(full, 151);   // music visualisers: a shader screensaver reads what plays
        gtab_ready = 1;
    }
    return &gtab;
}

int guest_panel_pending(void)
{
    return G.panel_host && G.micro && G.micro->state == PROG_PARKED;
}

void guest_panel_yield(struct prog *p)
{
    if (G.panel_host && G.micro == p && sysui_active() && !p->kill_req && !p->quit_deadline &&
        !appthreads_main_call_active(p)) prog_park(p);
}

int guest_panel_resume(void)
{
    if (!guest_panel_pending()) return PIN_E_INVAL;
    struct prog *p = G.micro;
    int code = loader_guest_continue(p);
    if (p->state == PROG_PARKED) return LOADER_PARKED;
    // loader_run_prog has hidden the guest and retired its display buffers.
    G.micro = G.panel_host = 0;
    G.tab_on = G.parked = 0;
    G.last_px = 0;
    G.tab_app[0] = 0;
    return code;
}

void guest_panel_close(void)
{
    if (!guest_panel_pending()) return;
    struct prog *p = G.micro;
    G.parked = 0;
    if (!G.hidden_micro) guest_hide(p);
    if (!p->quit_deadline) {
        abi_event_push(p, PIN_EV_QUIT_REQUEST, 0, HOME_GRACE_MS);
        p->quit_deadline = st_ms() + HOME_GRACE_MS;
    }
    // No further yield after a quit request. Run the normal grace/teardown.
    guest_panel_resume();
}

int guest_micro_running(void) { return G.micro != 0; }

// A Media browser can finish discovery and redraw while the selector or
// the shared player owns input. Off-tab and other guests still park fully.
int guest_tab_browsing(struct prog *p)
{
    return p && p == G.micro && G.tab_on && G.media_browser && G.parked &&
           G.tab_visible && !G.hidden_micro && sysui_tab_shows(G.tab_app);
}
static unsigned tab_clip_height(struct prog *p, unsigned h)
{
    if (!G.media_browser) return h;
    unsigned dock = (unsigned)sysui_tab_dock();
    unsigned body = dock < G.tab.h ? G.tab.h - dock : 0;
    if (G.body_h != body) {
        G.body_h = body;
        abi_event_push_ex(p, PIN_EV_VIEW_CHANGED, 0, (int)G.tab.w, (int)body, 0);
    }
    return h < body ? h : body;
}

int guest_present(struct prog *p, const void *px, const struct pin_plane *pl, unsigned sw, unsigned sh)
{
    if (!is_guest(p)) return 0;
    int micro = p == G.micro;
    if (micro ? G.hidden_micro : G.hidden_modal) return 1;    // quitting: never back on screen
    int x = 0, y = 0;
    if (micro && G.tab_on) {                // in its tab: placed in the body whatever it asks for
        unsigned cx, cy, cw, ch;
        G.last_px = 0;
        if (px && pl && !guest_tab_place(&G.tab, pl->src_w, pl->src_h, &x, &y, &cx, &cy, &cw, &ch)) {
            G.last_px = (const uint8_t *)px + (size_t)cy * pl->pitch + (size_t)cx * 4;
            G.last_w = cw; G.last_h = ch; G.last_pitch = pl->pitch;
            G.last_argb = pl->format == PIN_FMT_ARGB8888;
        }
        if (!G.parked || guest_tab_browsing(p)) {
            if (G.last_px) hvs_set_guest(G.last_px, G.last_w, tab_clip_height(p, G.last_h), G.last_pitch, x, y, G.last_argb, 0, 1);
            else hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, 1);
        }
    } else if (!px || !pl || guest_place(sw, sh, pl->src_w, pl->src_h, pl->dst_x, pl->dst_y, pl->dst_w, pl->dst_h, &x, &y)) {
        glass_off();
        hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, micro);
    } else {
        if (theme_stale()) theme_load();
        unsigned scrim = micro ? 0 : (G.theme.color[GTC_SCRIM] >> 24) * 0xFFF / 255;
        // its glass: an ARGB window only (an opaque one would hide it), built once per place and size
        if (pl->format == PIN_FMT_ARGB8888 && glass_wanted(p)) {
            if (!GL.on || GL.x != x || GL.y != y || GL.w != (int)pl->src_w || GL.h != (int)pl->src_h)
                glass_build(x, y, (int)pl->src_w, (int)pl->src_h, sw, sh);
        } else glass_off();
        hvs_set_guest(px, pl->src_w, pl->src_h, pl->pitch, x, y, pl->format == PIN_FMT_ARGB8888, scrim, micro);
    }
    hvs_refresh();                          // latched at the next vblank
    if (!G.first_seen && px) {
        G.first_seen = 1;
        G.t_first_us = us_now();
        if (micro && G.tab_on && sysui_tab_first_frame) sysui_tab_first_frame();
    }
    return 1;
}

static void hide_now(struct prog *p)
{
    glass_off();
    hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, p == G.micro);
    hvs_refresh();
    G.t_hidden_us = us_now();
    if (p == G.micro) G.hidden_micro = 1; else G.hidden_modal = 1;
}

void guest_hide(struct prog *p)
{
    if (!is_guest(p)) return;
    if (!G.t_quit_us) G.t_quit_us = us_now();
    if (!(p == G.micro ? G.hidden_micro : G.hidden_modal)) hide_now(p);
}

int guest_home(void)
{
    struct prog *p = cur == G.micro && G.micro ? G.micro : cur == G.modal && G.modal ? G.modal : 0;
    if (!p) return 0;
    if (p == G.micro && G.tab_on) { G.tab_close = 1; G.parked = 0; }   // Home is the OS's: the mini-dash closes with it
    if (!G.t_quit_us) G.t_quit_us = us_now();
    if (!(p == G.micro ? G.hidden_micro : G.hidden_modal)) hide_now(p);
    if (!p->quit_deadline) {
        abi_event_push(p, PIN_EV_QUIT_REQUEST, 0, HOME_GRACE_MS);
        p->quit_deadline = st_ms() + HOME_GRACE_MS;
    }
    return 1;
}

static void alarms_fire(uint64_t now)
{
    uint64_t next = 0;
    for (int i = 0; i < GUEST_BADGES; i++) {
        if (!G.alarm[i].id[0]) continue;
        if (G.alarm[i].at_us <= now) {
            const struct guest_badge *b = guest_badge_find(G.badges, GUEST_BADGES, G.alarm[i].id);
            guest_badge_put(G.badges, GUEST_BADGES, G.alarm[i].id, (b ? b->count : 0) + 1, G.alarm[i].text);
            st_log("guest: %s: alarm -> badge + toast", G.alarm[i].id);
            if (sysui_notify) sysui_notify(G.alarm[i].id, G.alarm[i].text);
            toast_post(G.alarm[i].id, 0, G.alarm[i].text[0] ? G.alarm[i].text : "Time's up", TOAST_HIGH, TT_SELF, "alarm");
            memset(&G.alarm[i], 0, sizeof G.alarm[i]);
            continue;
        }
        if (!next || G.alarm[i].at_us < next) next = G.alarm[i].at_us;
    }
    G.next_alarm_us = next;
}

static void open_pending(struct prog *front)
{
    char id[65], arg[64];
    if (G.micro || G.modal || !front || front->slot > SLOT_SHELL || !toast_take_micro(id, arg)) return;
    // Home on a microapp's toast: the mini-dash opens (the game pauses) and
    // the microapp opens over it on the toast's link
    sysui_overlay_open(SYSUI_PAGE_HOME);
#if USE_AUDIO
    audio_mute(1);
#endif
    guest_micro_open_arg(id, front->hid_prev, arg);
#if USE_AUDIO
    audio_mute(0);
#endif
    abi_social_after_micro();                // an accepted invite (docs/social.md)
}

void guest_frame(struct prog *p)
{
    if (!bgsched_is_bg(p)) vinput_frame(p); // virtual input: mouse events, remote idle release (agent F)
    if (G.next_alarm_us && us_now() >= G.next_alarm_us) alarms_fire(us_now());
    if (!is_guest(p) && !bgsched_is_bg(p)) {
        toast_frame(p);
        open_pending(p);
        if (p->slot == SLOT_SHELL) shell_idle(p);
    }
    if (is_guest(p)) wifi_kernel_frame();   // shells get this in pump(); guests may use the network too
}

int guest_is_modal(int gi)
{
    game_info_t info;
    int type = 0;
    if (games_internal(gi, &info, 0, &type, 0)) return 0;
    return guest_presentation(type, info.presentation) != GUEST_FULL;
}

// Run app gi in slot; fills the timing log. Returns the exit code.
static int run(int slot, int gi, const char *args, const unsigned char hid[8], struct prog **out)
{
    game_info_t info;
    const char *entry = "game.elf";
    if (games_internal(gi, &info, &entry, 0, 0)) return PIN_E_NOENT;
    st_log("guest: starting %s (%s)", info.id, slot == SLOT_MICRO ? "micro" : "modal");
    char gdir[128], sdir[128], err[96] = "";
    snprintf(gdir, sizeof gdir, PIN_GAMES "/%s", info.id);
    snprintf(sdir, sizeof sdir, PIN_SAVES "/%s", info.id);
    st_mkdir_p(sdir);
    theme_load();                           // Settings may have changed it since the last guest
    G.first_seen = 0;
    G.t_quit_us = G.t_hidden_us = G.t_first_us = 0;
    G.t_launch_us = us_now();
    if (slot == SLOT_MICRO) G.hidden_micro = 0; else G.hidden_modal = 0;
    if (slot == SLOT_MICRO) G.no_glass_micro = info.no_window_glass; else G.no_glass_modal = info.no_window_glass;
    glass_off();                            // a new window: built at its first frame
    // *out is set by the loader before the program first runs (guest_present needs it)
    struct prog *const target = &progs[slot];
    if (slot == SLOT_MICRO) {
        G.micro = target;
        G.panel_host = sysui_active() && loader_live_panel(cur) ? cur : 0;
    } else G.modal = target;
    struct prog *p = 0;
    int code = loader_run_guest(slot, info.id, gdir, sdir, entry, args,
                                slot == SLOT_MICRO ? LAUNCH_MICRO : LAUNCH_MODAL, hid, &p, err, sizeof err);
    if (code == LOADER_PARKED && p && p->state == PROG_PARKED) return code;
    uint64_t t_back = us_now();
    if (slot == SLOT_MICRO) { G.micro = 0; G.panel_host = 0; } else G.modal = 0;
    hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, slot == SLOT_MICRO);   // (already off; a failed start never showed one)
    if (out) *out = p;
    if (!p) { st_log("guest: %s failed to start: %s", info.id, err); return code; }
    st_log("guest: %s (%s) first frame %llu us after the launch", info.id, slot == SLOT_MICRO ? "micro" : "modal",
           (unsigned long long)(G.first_seen ? G.t_first_us - G.t_launch_us : 0));
    if (G.t_quit_us)
        st_log("guest: %s quit: window off %llu us after the quit, %s running again after %llu us (code %d)",
               info.id, (unsigned long long)(G.t_hidden_us - G.t_quit_us),
               slot == SLOT_MICRO ? "mini-dash" : "dashboard", (unsigned long long)(t_back - G.t_quit_us), code);
    return code;
}

int guest_modal_launch(struct prog *shell, int gi, const char *args)
{
    if (G.modal || G.micro) return PIN_E_BUSY;
    if (scrsave_running()) return PIN_E_BUSY;
    struct prog *p = 0;
    uint64_t t0 = us_now();
    int code = run(SLOT_SAVER, gi, args, shell->hid_prev, &p);
    // the dashboard carries on where it was; held keys stay "held" for it
    if (p) memcpy(shell->hid_prev, p->hid_prev, sizeof shell->hid_prev);
    cur = shell;
    uint64_t dt = us_now() - t0;
    abi_event_push(shell, PIN_EV_RESUMED_DRAFT, 0, (int)(dt > 0x7fffffffULL ? 0x7fffffff : dt));
    return p ? 0 : code;                     // 0: it ran (its exit code is in the log)
}

int guest_micro_list(struct guest_micro_info *out, int max)
{
    int n = 0;
    for (int i = 0; i < games_all_count() && n < max; i++) {
        game_info_t gi;
        int type = 0;
        if (games_internal(i, &gi, 0, &type, 0)) continue;
        if (!gi.playable || guest_presentation(type, gi.presentation) != GUEST_MICRO) continue;
        struct guest_micro_info *m = &out[n++];
        memset(m, 0, sizeof *m);
        snprintf(m->id, sizeof m->id, "%s", gi.id);
        snprintf(m->title, sizeof m->title, "%s", gi.title);
        const struct guest_badge *b = guest_badge_find(G.badges, GUEST_BADGES, gi.id);
        if (b) { m->badge = b->count; snprintf(m->badge_text, sizeof m->badge_text, "%s", b->text); }
        snprintf(m->tab_id, sizeof m->tab_id, "%s", gi.mtab_id);
        snprintf(m->tab_title, sizeof m->tab_title, "%s", gi.mtab_title);
        snprintf(m->tab_icon, sizeof m->tab_icon, "%s", gi.mtab_icon);
        m->tab_compact = gi.mtab_compact;
        m->hide_from_apps = gi.hide_from_apps;
    }
    return n;
}

int guest_micro_open(const char *id, const unsigned char hid[8]) { return guest_micro_open_arg(id, hid, 0); }

// ---- a microapp in its mini-dash tab (docs/minidash-tabs.md) ----------------
// Parked = paused at its own pause point with the mini-dash open over it:
// loader_overlay_active() is true again, so abi.c's pump runs the
// mini-dash's loop right there (input, panel, audio, network), exactly as
// over a paused game. Unparking ends that loop and the app carries on.
struct prog *guest_tab_owner(void) { return G.micro && G.tab_on ? G.tab_owner : 0; }
int guest_tab_parked(void) { return G.micro && G.tab_on && G.parked; }
const char *guest_tab_app(void) { return G.micro && G.tab_on ? G.tab_app : ""; }
int guest_tab_close_after(void) { int c = G.tab_close; G.tab_close = 0; return c; }
int guest_tab_full_after(void) { int c = G.tab_full; G.tab_full = 0; return c; }

static void tab_window(int on)
{
    int x, y;
    unsigned cx, cy, cw, ch;
    G.tab_visible = on;
    if (on && G.last_px && !guest_tab_place(&G.tab, G.last_w, G.last_h, &x, &y, &cx, &cy, &cw, &ch))
        hvs_set_guest(G.last_px, G.last_w, tab_clip_height(G.micro, G.last_h), G.last_pitch, x, y, G.last_argb, 0, 1);
    else hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, 1);
    hvs_refresh();
}
static void park(int dt, int window)
{
    if (!G.micro || !G.tab_on || G.parked || G.hidden_micro) return;
    G.parked = 1;
    if (G.media_browser) abi_event_push(G.micro, PIN_EV_INPUT_FOCUS, 0, 0);
    st_log("guest: %s parked in its tab (%s)", G.tab_app, dt ? "tab change" : "unfocus");
    tab_window(window);
    if (sysui_tab_from_app) sysui_tab_from_app(dt);
}
void guest_tab_focus(int from_above)
{
    if (!guest_tab_parked()) return;
    tab_window(1);
    if (G.media_browser) abi_event_push_ex(G.micro, PIN_EV_INPUT_FOCUS, 0, 1,
                                           from_above ? PIN_FOCUS_FROM_ABOVE : 0, 0);
    G.parked = 0;                            // the mini-dash's loop in the app's pump ends; it runs on
}
void guest_tab_show(int on) { if (guest_tab_parked()) tab_window(on); }
void guest_tab_quit(void)
{
    if (!G.micro || !G.tab_on) return;
    struct prog *p = G.micro;
    G.parked = 0;
    if (!G.t_quit_us) G.t_quit_us = us_now();
    if (!G.hidden_micro) hide_now(p);
    if (!p->quit_deadline) {
        abi_event_push(p, PIN_EV_QUIT_REQUEST, 0, HOME_GRACE_MS);
        p->quit_deadline = st_ms() + HOME_GRACE_MS;
    }
}
uint32_t guest_tab_steal(struct prog *p)
{
    return p && p == G.micro && G.tab_on && !G.parked ? (1u << PIN_PAD_LB) | (1u << PIN_PAD_RB) : 0;
}
void guest_tab_stolen(struct prog *p, uint32_t pressed)
{
    if (!guest_tab_steal(p) || !pressed || G.hidden_micro) return;
    park(pressed & (1u << PIN_PAD_LB) ? -1 : 1, 0);
}
int guest_tab_unfocus(struct prog *p)
{
    if (!p || p != G.micro || !G.tab_on) return PIN_E_INVAL;
    park(0, 1);
    return 0;
}

int guest_tab_player(struct prog *p)
{
    if (!p || p != G.micro || !G.tab_on || !G.media_browser || G.parked || !sysui_tab_dock())
        return PIN_E_NOENT;
    park(0, 1);
    sysui_tab_player();
    return 0;
}

int guest_tab_full(struct prog *p)
{
    if (!p || p != G.micro || !G.tab_on) return PIN_E_INVAL;
    st_log("guest: %s opens full", G.tab_app);
    G.tab_full = 1;
    guest_tab_quit();
    return 0;
}

int guest_micro_open_tab(const char *id, const unsigned char hid[8], const struct guest_tab *t)
{
    if (G.micro || !id || !t) return PIN_E_BUSY;
    int gi = games_find(id);
    if (gi < 0) return PIN_E_NOENT;
    game_info_t info;
    int type = 0;
    if (games_internal(gi, &info, 0, &type, 0) || guest_presentation(type, info.presentation) != GUEST_MICRO)
        return PIN_E_NOENT;
    char args[96];
    if (guest_tab_args(args, sizeof args, t)) return PIN_E_INVAL;
    struct prog *host = cur;
    G.tab_owner = host;
    G.media_browser = !strcmp(t->id, "media");
    G.tab_visible = 1; G.body_h = t->h;
    G.tab = *t; G.tab_on = 1; G.parked = 0; G.tab_close = 0; G.tab_full = 0; G.last_px = 0;
    snprintf(G.tab_app, sizeof G.tab_app, "%s", id);
    st_log("guest: %s in tab %s, body %ux%u at %d,%d%s", id, t->id, t->w, t->h, t->x, t->y, t->compact ? "" : " (not compact)");
    int code = run(SLOT_MICRO, gi, args, hid, 0);
    if (guest_panel_pending()) return code;
    G.tab_on = 0; G.parked = 0; G.last_px = 0; G.tab_app[0] = 0;
    cur = host;
    return code;
}

int guest_micro_open_arg(const char *id, const unsigned char hid[8], const char *arg)
{
    if (G.micro || !id) return PIN_E_BUSY;
    int gi = games_find(id);
    if (gi < 0) return PIN_E_NOENT;
    game_info_t info;
    int type = 0;
    if (games_internal(gi, &info, 0, &type, 0) || guest_presentation(type, info.presentation) != GUEST_MICRO)
        return PIN_E_NOENT;
    struct prog *host = cur;                 // the paused game (or shell) under the mini-dash
    char args[80] = "";
    if (arg && arg[0]) snprintf(args, sizeof args, "open=%s", arg);
    int code = run(SLOT_MICRO, gi, args, hid, 0);
    cur = host;
    return code;
}

// Keep the 128-byte guest ABI and its legacy 0..30 field unchanged.
int guest_blur_pct(const struct guest_theme *t)
{
    return t->glass_blur ? G.blur_pct : 0;
}

int guest_abi_theme_get(struct guest_theme *t)
{
    if (!t) return PIN_E_INVAL;
    uint32_t want = t->size;
    if (theme_stale()) theme_load();
    if (!want || want > sizeof *t) want = sizeof *t;
    struct guest_theme th = G.theme;
    th.flags |= window_glass_flag();        // the OS draws the glass under the caller's window
    memcpy(t, &th, want);
    t->size = want;
    return 0;
}

int guest_abi_micro_notify_at(uint64_t when_us, const char *text)
{
    struct prog *p = cur;
    if (!p) return PIN_E_INVAL;
    int slot = -1;
    for (int i = 0; i < GUEST_BADGES; i++)
        if (G.alarm[i].id[0] && !strcmp(G.alarm[i].id, p->id)) slot = i;
    if (!when_us) {                                   // cancel
        if (slot >= 0) memset(&G.alarm[slot], 0, sizeof G.alarm[slot]);
    } else {
        for (int i = 0; i < GUEST_BADGES && slot < 0; i++) if (!G.alarm[i].id[0]) slot = i;
        if (slot < 0) return PIN_E_NOMEM;
        snprintf(G.alarm[slot].id, sizeof G.alarm[slot].id, "%s", p->id);
        G.alarm[slot].at_us = (uint64_t)((int64_t)when_us - p->t_off_us);   // the app's clock -> the kernel's
        snprintf(G.alarm[slot].text, sizeof G.alarm[slot].text, "%s", text ? text : "");
    }
    alarms_fire(us_now());                            // recompute the next one (fires a past one now)
    return 0;
}

int guest_abi_micro_badge(uint32_t count, const char *text)
{
    if (!cur) return PIN_E_INVAL;
    char tx[40] = "";
    if (text) snprintf(tx, sizeof tx, "%s", text);
    return guest_badge_put(G.badges, GUEST_BADGES, cur->id, count, tx) ? PIN_E_NOMEM : 0;
}

#endif // GUEST_HOST
