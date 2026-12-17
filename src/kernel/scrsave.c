// scrsave.c - screensavers: idle timer, launch over the dashboard, instant
// exit on input. See scrsave.h and docs/screensavers.md. GPL-2.0-or-later.
//
// How the fast path works:
//   - The shell (dashboard) calls a pause point (present / vsync / yield)
//     every frame. When it has been idle long enough, scrsave_frame() runs
//     the screensaver from INSIDE that pause point, in its own memory slot
//     (SLOT_SAVER), on a context of its own. The shell is not unloaded: it is
//     simply in the middle of a very long frame.
//   - The screensaver also calls pause points every frame; its input polling
//     pushes events through abi.c, which calls scrsave_event(). The first key,
//     button or stick movement re-shows the shell's last committed frame right
//     there (one HVS flip), marks the screensaver killed and lets its pause
//     point switch away. The kernel tears it down (BOs, files, sockets) and the
//     shell's pause point returns. The key itself never reaches the shell.
//   - No mini-dash, no suspend, no quit request: a screensaver gets none of
//     them (sysui caps are for the game slot; Home also just wakes).
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "scrsave.h"
#include "guest.h"
#include "pin_abi.h"
#include "../lib/json.h"

// ======================================================= pure part ======

static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) if (lc((unsigned char)*a) != lc((unsigned char)*b)) return 0;
    return *a == *b;
}

// The store's app category "Screen savers" (any case), or "screensaver".
int scrsave_category_is_saver(const char *c)
{
    return c && (ieq(c, "screen savers") || ieq(c, "screensaver"));
}

static void read_rotation(struct scrsave_rotation *r, const char *js, const json_tok_t *t, int n,
                          const char *key, const char *legacy)
{
    int a = json_obj_get(js, t, n, 0, key);
    if (a < 0 || t[a].type != JSON_ARR) {
        if (*legacy && strlen(legacy) <= 64) {
            strcpy(r->id[0], legacy);
            r->configured = r->count = 1;
        }
        return;
    }
    r->configured = 1;
    for (int i = 0; i < t[a].size && r->count < SCRSAVE_MAX; ++i) {
        int v = json_arr_get(t, n, a, i);
        char id[66];
        if (v < 0 || t[v].type != JSON_STR || json_str(js, &t[v], id, sizeof id) <= 0 || strlen(id) > 64) continue;
        int k = 0;
        while (k < r->count && strcmp(id, r->id[k])) ++k;
        if (k == r->count) strcpy(r->id[r->count++], id);
    }
}

int scrsave_cfg_parse(const char *js, size_t n, struct scrsave_cfg *c)
{
    memset(c, 0, sizeof *c);
    c->timeout_min = SCRSAVE_DEFAULT_MIN;
    c->choice[0] = 0;
    c->music_on = 0;
    c->music_choice[0] = 0;
    if (!js || !n) return 0;
    json_tok_t t[2 * SCRSAVE_MAX + 32];
    int nt = json_parse(js, n, t, sizeof t / sizeof t[0]);
    if (nt <= 0 || t[0].type != JSON_OBJ) return 0;
    int64_t v;
    if (json_get_int(js, t, nt, 0, "timeout_min", &v) == 0 && v >= 0 && v <= 24 * 60) c->timeout_min = (int)v;
    char ch[72];
    if (json_get_str(js, t, nt, 0, "choice", ch, sizeof ch) >= 0 && strcmp(ch, "random"))
        snprintf(c->choice, sizeof c->choice, "%s", ch);
    if (json_get_str(js, t, nt, 0, "music_choice", ch, sizeof ch) >= 0 && ch[0] && strcmp(ch, "off")) {
        c->music_on = 1;
        if (strcmp(ch, "random")) snprintf(c->music_choice, sizeof c->music_choice, "%s", ch);
    }
    read_rotation(&c->rotation[0], js, t, nt, "rotation", c->choice);
    read_rotation(&c->rotation[1], js, t, nt, "audio_rotation", c->music_choice);
    return 0;
}

int scrsave_is_activity(int type, int value)
{
    switch (type) {
    case PIN_EV_KEY_DOWN:
    case PIN_EV_KEY_UP:
        return 1;
    case PIN_EV_MOUSE_BUTTON:                   // a press; a release alone (a device let go) is not
        return value != 0;
    case PIN_EV_MOUSE_WHEEL:
        return value != 0;                      // (horizontal: scrsave_event checks value2)
    case PIN_EV_PAD_BUTTON:
        return value != 0;                      // a press (releases follow presses)
    case PIN_EV_PAD_AXIS:
        return value > SCRSAVE_AXIS_DZ || value < -SCRSAVE_AXIS_DZ;
    default:
        return 0;
    }
}

int scrsave_mouse_travel(uint32_t *acc, uint64_t *last_ms, uint64_t now_ms, int dx, int dy)
{
    uint32_t d = (uint32_t)(dx < 0 ? -dx : dx) + (uint32_t)(dy < 0 ? -dy : dy);
    if (!d) return 0;                           // an empty report: not even a restart of the window
    if (now_ms - *last_ms > SCRSAVE_MOUSE_MS) *acc = 0;
    *last_ms = now_ms;
    *acc += d;
    if (*acc < SCRSAVE_MOUSE_PX) return 0;
    *acc = 0;
    return 1;
}

int scrsave_pick(int n, int prev, uint64_t seed)
{
    if (n <= 0) return -1;
    if (n == 1) return 0;
    seed ^= seed >> 33; seed *= 0xff51afd7ed558ccdULL; seed ^= seed >> 33;
    if (prev < 0 || prev >= n) return (int)(seed % (uint64_t)n);
    int k = (int)(seed % (uint64_t)(n - 1));    // any but prev
    return k >= prev ? k + 1 : k;
}

// ===================================================== kernel part ======
#ifndef SCRSAVE_HOST
#include <stdlib.h>
#include "loader.h"
#include "loader_int.h"
#include "inputdev.h"
#include "kernel.h"
#include "storage.h"
#include "storage_int.h"
#include "games.h"
#include "sysui.h"
#if USE_AUDIO
#include "audio.h"
#endif
#include "sysdrive.h"
#include "wifi.h"
#define SCRSAVE_CFG SYS_DRV "/system/config/screensaver.json"
#include "../net/net.h"

// timezone and default store for the screensaver's argv (weak: builds
// without the network or the system drive simply leave them out)
const char *nettime_timezone(void) __attribute__((weak));
int sysupdate_store_url(char *out, size_t n) __attribute__((weak));
// the media session (media.c; weak: builds and host tests without it play nothing)
int media_get(const char *app, struct pin_media_status *out, uint64_t now_us) __attribute__((weak));

#define IDLE_CFG_READ_S   50        // re-read the config once per idle stretch, at this idle time
#define NET_BUSY_FRAMES   400       // > this many ethernet frames in NET_WINDOW_MS = a transfer: wait
#define NET_WINDOW_MS     10000

static uint64_t us_now(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }

static struct {
    uint64_t last_input_us;          // last user activity (any program)
    int cfg_read;                    // config read in this idle stretch
    struct scrsave_cfg cfg;
    int running;
    struct prog *saver, *shell;
    char last[2][65];                 // resume each rotation independently
    char ids[SCRSAVE_MAX][65];        // snapshot IDs, never registry indices across a slice
    int count, at, audio, step, preview, visualiser;
    int held;
    // wake timing
    uint64_t t_wake_us, t_shown_us;
    int woke;
    // shell-side inhibit (rc7 proposal) and the network-busy heuristic
    struct prog *inhibit_by;
    uint64_t net_t;
    uint32_t net_frames;
    int net_busy;
    uint64_t next_try_us;            // after a failed launch, try again later
    // the run in progress (it may end at a later pause point: background tick)
    char run_id[72], err[96];
    const char *why;                 // what woke it
    uint64_t t0;
    // background tick (agent D): the shell gets a slice every SCRSAVE_TICK_MS
    int tick;                        // this run gives slices (idle runs, not Preview)
    int parked;                      // the screensaver stepped aside: the shell is in its slice
    int slice_done;                  // the shell committed a frame in its slice
    uint64_t tick_at_us, slice_t0_us, slice_max_us;
    uint32_t slices;
} S;

int scrsave_running(void) { return S.running; }
const char *scrsave_running_id(void) { return S.running ? S.run_id : ""; }

static void cfg_load(void)
{
    size_t n = 0;
    char *js = st_read_file(SCRSAVE_CFG, 9216, &n);
    scrsave_cfg_parse(js, js ? n : 0, &S.cfg);
    free(js);
    S.cfg_read = 1;
}

static void touch(void)
{
    S.last_input_us = us_now();
    S.cfg_read = 0;
}

// Wake: show the shell's last frame now, then let the screensaver's pause
// point switch away (kill_req). Called on the screensaver's context.
static void wake(const char *why)
{
    if (!S.running || S.woke) return;
    S.woke = 1;
    S.why = why;
    S.t_wake_us = us_now();
    S.saver->kill_req = 1;
    if (S.visualiser) abi_display_reveal(S.shell);
    else abi_display_restore(S.shell);
    S.t_shown_us = us_now();
}

// The OS already handles consumer media and volume keys before dispatch.
int media_send(const char *, int, uint32_t, uint32_t, int64_t, const void *, uint32_t) __attribute__((weak));
void su_saver_media(int active) __attribute__((weak));

int scrsave_event(struct prog *p, int type, int code, int value, int value2)
{
    if (S.running && p == S.saver && !S.woke) {
        int pad = type == PIN_EV_PAD_BUTTON;
        if (pad || type == PIN_EV_KEY_DOWN || type == PIN_EV_KEY_UP) {
            int down = pad ? value != 0 : type == PIN_EV_KEY_DOWN;
            int action = code == (pad ? PIN_PAD_LB : 0x50) ? 1 :
                         code == (pad ? PIN_PAD_RB : 0x4f) ? 2 :
                         code == (pad ? PIN_PAD_UP : 0x52) ? 3 :
                         code == (pad ? PIN_PAD_DOWN : 0x51) ? 4 : 0;
            if (action) {
                int mask = 1 << (action + pad * 4);
                if (!down) { S.held &= ~mask; return 1; }
                if (S.held & mask) return 1;
                S.held |= mask;
                touch();
                if (action <= 2) {
                    if (media_send) media_send(0, 1, PIN_MEDIA_SRC_OS,
                        action == 1 ? PIN_MEDIA_CMD_PREV : PIN_MEDIA_CMD_NEXT, 0, 0, 0);
                } else if (S.count > 0 && !S.step && (S.count > 1 || S.at < 0)) {
                    S.step = action == 3 ? 1 : -1;
                    p->kill_req = 1; // tear down only the saver, keep the owner parked
                }
                return 1;
            }
        }
    }
    static uint32_t m_acc;
    static uint64_t m_last;
    int act;
    if (type == PIN_EV_MOUSE_MOVE) act = scrsave_mouse_travel(&m_acc, &m_last, us_now() / 1000, value, value2);
    else if (type == PIN_EV_MOUSE_WHEEL) act = value != 0 || value2 != 0;
    else act = scrsave_is_activity(type, value);
    if (!act) return 0;
    touch();
    if (S.running && p == S.saver && (type != PIN_EV_KEY_UP)) {   // a release of a key held at start doesn't wake
        static const char *names[] = { [PIN_EV_KEY_DOWN] = "input: key", [PIN_EV_MOUSE_MOVE] = "input: mouse move",
                                       [PIN_EV_MOUSE_BUTTON] = "input: mouse button", [PIN_EV_MOUSE_WHEEL] = "input: mouse wheel",
                                       [PIN_EV_PAD_BUTTON] = "input: pad button", [PIN_EV_PAD_AXIS] = "input: pad stick" };
        wake(type >= 0 && type < (int)(sizeof names / sizeof names[0]) && names[type] ? names[type] : "input");
    }
    return 0;
}

int scrsave_wake_home(void)
{
    touch();
    if (!S.running || cur != S.saver) return 0;
    wake("home");
    return 1;
}

static void slice_end(void);
static int finish(int code, int shell_alive);
static int after_run(int code);

void scrsave_inhibit(struct prog *p, int on)
{
    if (on) scrsave_wake_for_shell(p);          // agent D: in a background slice: the screensaver ends
    if (on) S.inhibit_by = p;
    else if (S.inhibit_by == p) S.inhibit_by = 0;
}

// Is anything playing (a media session in PLAYING)? Music visualisers are
// for then, and the network that streams it is not a transfer to protect.
static int media_playing(void)
{
    if (!media_get) return 0;
    struct pin_media_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;
    return media_get(0, &st, us_now()) == 0 && st.state == PIN_MEDIA_PLAYING;
}

static int saver_info(int i, game_info_t *info)
{
    int type = 0;
    return i >= 0 && !games_internal(i, info, 0, &type, 0) && type == 3 &&
           info->playable && scrsave_category_is_saver(info->category);
}

// Resolve installed, runnable members in the order the user added them.
// New installations inherit the original catalogue until a list is edited.
static void rotation(int audio)
{
    const struct scrsave_rotation *r = &S.cfg.rotation[audio];
    int n = r->configured ? r->count : games_all_count();
    S.count = 0;
    S.at = -1;
    S.audio = audio;
    for (int k = 0; k < n && S.count < SCRSAVE_MAX; k++) {
        game_info_t g;
        int i = r->configured ? games_find(r->id[k]) : k;
        if (!saver_info(i, &g) || (audio && !g.music_viz) || (!r->configured && !audio && g.music_viz)) continue;
        if (!strcmp(S.last[audio], g.id)) S.at = S.count;
        snprintf(S.ids[S.count++], sizeof S.ids[0], "%s", g.id);
    }
}

static void build_args(char *a, size_t n, int preview)
{
    size_t k = 0;
    a[0] = 0;
    if (nettime_timezone) {
        const char *tz = nettime_timezone();
        if (tz && tz[0] && strlen(tz) < 48) k += (size_t)snprintf(a + k, n - k, "tz=%s", tz);
    }
    if (sysupdate_store_url && k < n) {
        char u[200];
        // 1 = from the user's stores.json, 0 = the built-in default: either is a store
        // (the old "== 0" test dropped store= on every console with one configured)
        sysupdate_store_url(u, sizeof u);
        if (u[0] && !strchr(u, ' ') && strlen(u) < sizeof u - 1)
            k += (size_t)snprintf(a + k, n - k, "%sstore=%s", k ? " " : "", u);
    }
    if (preview && k < n) snprintf(a + k, n - k, "%spreview=1", k ? " " : "");
}

static int launch_member(const char *id)
{
    int gi = games_find(id);
    game_info_t info;
    const char *entry = "game.elf";
    if (!saver_info(gi, &info) || (S.audio && !info.music_viz) ||
        games_internal(gi, &info, &entry, 0, 0)) return PIN_E_NOENT;
    // a data-only screensaver (a shader package) is run by its engine, in the package's own folders
    const char *run_id = info.id;
    if (games_saver_engine(gi, &run_id, &entry) < 0) return PIN_E_NOENT;
    char gdir[128], sdir[128], args[128];
    snprintf(gdir, sizeof gdir, PIN_GAMES "/%s", info.id);
    snprintf(sdir, sizeof sdir, PIN_SAVES "/%s", info.id);
    st_mkdir_p(sdir);
    build_args(args, sizeof args, S.preview);
    S.err[0] = 0;
    snprintf(S.run_id, sizeof S.run_id, "%s", info.id);
    if (S.at >= 0 && (S.audio || !S.preview))
        snprintf(S.last[S.audio], sizeof S.last[0], "%s", info.id);
    S.tick_at_us = us_now() + SCRSAVE_TICK_MS * 1000ULL;
    st_log("scrsave: %s %s%s", S.preview ? "previewing" : "starting", info.id, S.audio ? " (audio rotation)" : "");
    return loader_run_saver(run_id, gdir, sdir, entry, args, &S.saver, S.err, sizeof S.err);
}

static int run_saver(struct prog *shell, const char *id, int preview, int visualiser)
{
    if (S.running) return PIN_E_BUSY;
    if (!storage_mounted()) return PIN_E_NOENT;
    if (preview || !S.cfg_read) cfg_load();
    int explicit_id = id && *id;
    rotation(visualiser || (!explicit_id && media_playing()));
    if (explicit_id) {
        game_info_t g;
        if (!saver_info(games_find(id), &g)) return PIN_E_NOENT;
        S.at = -1; // previews outside the list can still jump to its first/last member
        for (int i = 0; i < S.count; ++i) if (!strcmp(id, S.ids[i])) S.at = i;
    } else {
        if (!S.count) {
            if (!preview) S.next_try_us = us_now() + 5000000ULL;
            return PIN_E_NOENT;
        }
        S.at = (S.at + 1) % S.count;
        id = S.ids[S.at];
    }
    S.preview = preview;
    S.visualiser = visualiser;
    S.held = S.step = 0;
    S.saver = 0;

    S.shell = shell;
    S.woke = 0;
    S.why = "input";
    S.running = 1;
    S.parked = 0;
    S.tick = !preview;                           // a Preview is the shell's own call: it waits for the end
    S.slices = 0;
    S.slice_max_us = 0;
#if USE_AUDIO
    audio_mute(1); // mute the foreground queue, leave the background player running
#endif
    S.t0 = us_now();
    return after_run(launch_member(id));
}

int scrsave_run(struct prog *shell, const char *id, int preview)
{
    return run_saver(shell, id, preview, 0);
}

// A manual start uses the preview lifecycle (no dashboard background
// slices). Control returns to the mini-dash, possibly inside a parked tab.
int scrsave_visualiser(struct prog *owner)
{
    if (!owner || (owner->slot != SLOT_SHELL && owner->slot != SLOT_GAME)) return PIN_E_BUSY;
    struct prog *caller = cur;
    int result = run_saver(owner, 0, 1, 1);
    cur = caller;                       // finish and rotation restore the display owner
    return result == -9 && S.woke ? 0 : result;
}

// The screensaver's run is over (its exit code): the shell carries on.
// shell_alive 0: the shell itself has gone (scrsave_shell_gone).
static int finish(int code, int shell_alive)
{
    uint64_t t_back = us_now();
    struct prog *shell = S.shell;
    if (su_saver_media) su_saver_media(0);
    S.running = 0;
    S.parked = 0;
    if (shell_alive) {
        // held keys stay "held" for the shell, so the wake key is never
        // delivered as a KEY_DOWN (its later release arrives as KEY_UP)
        if (S.saver) memcpy(shell->hid_prev, S.saver->hid_prev, sizeof shell->hid_prev);
        cur = shell;
        // Event consumption alone leaves per-player snapshot taps pending.
        inputdev_clear_taps();
        if (S.visualiser) abi_display_reveal(shell);
        else abi_display_restore(shell);
    }
#if USE_AUDIO
    audio_mute(0);
#endif
    if (code < 0 && !S.woke && S.err[0]) st_log("scrsave: %s failed: %s", S.run_id, S.err);
    if (S.woke)
        st_log("scrsave: woke (%s): dashboard shown %llu us after it, %s torn down and the dashboard running after %llu us",
               S.why ? S.why : "?", (unsigned long long)(S.t_shown_us - S.t_wake_us), S.run_id,
               (unsigned long long)(t_back - S.t_wake_us));
    else
        st_log("scrsave: %s ended by itself (%d) after %llu s", S.run_id, code, (unsigned long long)((t_back - S.t0) / 1000000));
    if (S.slices)
        st_log("scrsave: %u background slices for the dashboard, longest %llu us", (unsigned)S.slices,
               (unsigned long long)S.slice_max_us);
    if (shell_alive && !S.visualiser)
        abi_event_push(shell, PIN_EV_RESUMED_DRAFT, 0, (int)((t_back - S.t0) > 0x7fffffffULL ? 0x7fffffff : (t_back - S.t0)));
    touch();
    if (code < 0 && !S.woke) S.next_try_us = us_now() + 60ULL * 1000000;   // broken: not every frame
    return code;
}

// After the screensaver ran (its start, or on after a slice): parked = the
// shell's background slice begins, it returns from its pause point now.
static int after_run(int code)
{
    // Loop on the owner's stack. No recursive launches or intervening
    // display restore, RESUMED event or audio toggle when changing shader.
    while (code != LOADER_PARKED && S.step && !S.woke) {
        S.at = S.at < 0 ? (S.step > 0 ? 0 : S.count - 1) : (S.at + S.step + S.count) % S.count;
        S.step = S.held = 0;            // the new guest blocks held inputs on entry
        cur = S.shell;
        code = launch_member(S.ids[S.at]);
    }
    if (code == LOADER_PARKED) {
        S.parked = 1;
        S.slice_done = 0;
        S.slice_t0_us = us_now();
        S.slices++;
        abi_event_push(S.shell, SCRSAVE_EV_BG_TICK, 0, SCRSAVE_TICK_MS);
        return code;
    }
    return finish(code, 1);
}

// The shell's slice is over (on its context): the screensaver runs on until
// its next tick (parks again) or its end.
static void slice_end(void)
{
    uint64_t sl = us_now() - S.slice_t0_us;
    if (sl > S.slice_max_us) S.slice_max_us = sl;
    S.parked = 0;
    S.tick_at_us = us_now() + SCRSAVE_TICK_MS * 1000ULL;
    after_run(loader_guest_continue(S.saver));
}

int scrsave_covers(const struct prog *p) { return S.running && S.parked && p == S.shell; }

void scrsave_slice_done(const struct prog *p) { if (scrsave_covers(p)) S.slice_done = 1; }

// End a parked screensaver: it is run once more and stops at its pause point
// (kill_req), torn down like any wake.
static int end_parked(const char *why, int shell_alive)
{
    S.woke = 1;
    S.why = why;
    S.t_wake_us = us_now();
    S.saver->kill_req = 1;
    if (shell_alive) abi_display_restore(S.shell);
    S.t_shown_us = us_now();
    S.parked = 0;
    return finish(loader_guest_continue(S.saver), shell_alive);
}

void scrsave_wake_for_shell(const struct prog *p)
{
    if (scrsave_covers(p)) end_parked("the dashboard needs the screen", 1);
}

void scrsave_wake_any(const char *why)
{
    if (!S.running) return;
    if (S.parked) end_parked(why, 1);
    else wake(why);
}

void scrsave_shell_gone(void)
{
    if (S.running && S.parked) end_parked("the dashboard ended", 0);
}

// Ethernet transfers (downloads, remote installs) keep the dashboard busy:
// the screensaver would freeze them. Counted per NET_WINDOW_MS. Not asked
// while media plays (scrsave_frame).
static int net_busy(void)
{
    uint64_t now = st_ms();
    if (now - S.net_t < NET_WINDOW_MS) return S.net_busy;
    struct net_status ns;
    memset(&ns, 0, sizeof ns);
    net_status(&ns);
    S.net_busy = S.net_t && ns.rx_frames - S.net_frames > NET_BUSY_FRAMES;
    S.net_frames = ns.rx_frames;
    S.net_t = now;
    return S.net_busy;
}

void scrsave_frame(struct prog *p)
{
    if (scrsave_covers(p)) {                     // agent D: the shell's background slice
        if (S.slice_done || us_now() - S.slice_t0_us >= SCRSAVE_SLICE_MAX_MS * 1000ULL) slice_end();
        return;
    }
    guest_frame(p);                              // modal apps / microapps (guest.c)
    if (S.running) {
        if (p == S.saver) {
            wifi_kernel_frame();                 // screensavers may use the network (Wi-Fi too)
            // Input reports already generate edges. Only bridge held controls
            // across the first poll of a replacement, whose HID history is
            // empty. The release may have happened while the app loaded.
            if (!S.step) S.held = 0;
            if (su_saver_media && !S.woke && !S.step) su_saver_media(1);
            if (S.tick && !S.woke && !p->kill_req && us_now() >= S.tick_at_us)
                prog_park(p);                    // agent D: the shell's slice; returns when it is over
        }
        return;
    }
    if (!S.last_input_us) touch();
    if (p->slot != SLOT_SHELL) { touch(); return; }   // a game runs: never idle
    if (sysui_active() || p->job_running || S.inhibit_by == p) { touch(); return; }
    uint64_t now = us_now(), idle = now - S.last_input_us;
    if (!S.cfg_read && idle >= IDLE_CFG_READ_S * 1000000ULL) cfg_load();
    if (!S.cfg_read || !S.cfg.timeout_min) return;
    if (idle < (uint64_t)S.cfg.timeout_min * 60000000ULL || now < S.next_try_us) return;
    // a stream that is playing (DLNA, internet radio) is not a transfer the saver would freeze:
    // the player keeps running in the background under it
    if (!media_playing() && net_busy()) return;
    if (p->kill_req || p->quit_deadline) return;
    scrsave_run(p, 0, 0);
}

#endif // SCRSAVE_HOST
