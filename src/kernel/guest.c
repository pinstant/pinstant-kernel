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

void guest_theme_from_json(const char *js, size_t n, struct guest_theme *t)
{
    uint32_t mode = GUEST_THEME_DARK, accent = GUEST_ACCENT_DEFAULT, flags = 0;
    int64_t scale = 100;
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
        }
    }
    guest_theme_derive(mode, accent, t);
    t->text_scale = (uint32_t)scale;
    t->flags = flags;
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
#include "sysui.h"
#include "scrsave.h"
#include "bgsched.h"
#include "toast.h"
#include "vinput.h"
#include "pointer.h"
#if USE_AUDIO
#include "audio.h"
#endif
#include "sysdrive.h"
#include "wifi.h"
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
    struct prog *modal, *micro;         // running guests (modal in SLOT_SAVER)
    int hidden_modal, hidden_micro;     // window already off (quitting)
    struct guest_theme theme;
    int theme_read;
    uint32_t theme_seen,theme_drive;
    struct guest_badge badges[GUEST_BADGES];
    // timing for the log (docs/modal-apps.md "Measuring")
    uint64_t t_launch_us, t_first_us, t_quit_us, t_hidden_us;
    int first_seen;
    // micro_notify_at: the kernel raises a badge at a time, no app code runs
    struct { char id[65]; uint64_t at_us; char text[40]; } alarm[GUEST_BADGES];
    uint64_t next_alarm_us;             // 0 = none (one compare per pause point)
} G;

// mini-dash toast for a fired alarm, if sysui (agent G) offers one
void sysui_notify(const char *app_id, const char *text) __attribute__((weak));

static uint32_t theme_generation=1;
void guest_theme_path_changed(const char *path)
{
    if(path&&ieq(path,THEME_CFG))__atomic_add_fetch(&theme_generation,1,__ATOMIC_RELEASE);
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
    guest_theme_from_json(js, js ? n : 0, &G.theme);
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
_Static_assert(sizeof gtab == 16 + 8 * 151, "rc7 + extensions: 151 entries");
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
        gtab_ready = 1;
    }
    return &gtab;
}

int guest_micro_running(void) { return G.micro != 0; }

int guest_present(struct prog *p, const void *px, const struct pin_plane *pl, unsigned sw, unsigned sh)
{
    if (!is_guest(p)) return 0;
    int micro = p == G.micro;
    if (micro ? G.hidden_micro : G.hidden_modal) return 1;    // quitting: never back on screen
    int x = 0, y = 0;
    if (!px || !pl || guest_place(sw, sh, pl->src_w, pl->src_h, pl->dst_x, pl->dst_y, pl->dst_w, pl->dst_h, &x, &y)) {
        hvs_set_guest(0, 0, 0, 0, 0, 0, 0, 0, micro);
    } else {
        if (theme_stale()) theme_load();
        unsigned scrim = micro ? 0 : (G.theme.color[GTC_SCRIM] >> 24) * 0xFFF / 255;
        hvs_set_guest(px, pl->src_w, pl->src_h, pl->pitch, x, y, pl->format == PIN_FMT_ARGB8888, scrim, micro);
    }
    hvs_refresh();                          // latched at the next vblank
    if (!G.first_seen && px) {
        G.first_seen = 1;
        G.t_first_us = us_now();
    }
    return 1;
}

static void hide_now(struct prog *p)
{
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
    // *out is set by the loader before the program first runs (guest_present needs it)
    struct prog *const target = &progs[slot];
    if (slot == SLOT_MICRO) G.micro = target; else G.modal = target;
    struct prog *p = 0;
    int code = loader_run_guest(slot, info.id, gdir, sdir, entry, args,
                                slot == SLOT_MICRO ? LAUNCH_MICRO : LAUNCH_MODAL, hid, &p, err, sizeof err);
    uint64_t t_back = us_now();
    if (slot == SLOT_MICRO) G.micro = 0; else G.modal = 0;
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
    }
    return n;
}

int guest_micro_open(const char *id, const unsigned char hid[8]) { return guest_micro_open_arg(id, hid, 0); }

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

int guest_abi_theme_get(struct guest_theme *t)
{
    if (!t) return PIN_E_INVAL;
    uint32_t want = t->size;
    if (theme_stale()) theme_load();
    if (!want || want > sizeof *t) want = sizeof *t;
    memcpy(t, &G.theme, want);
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
