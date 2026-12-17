// volkeys.c - the keyboard's volume keys (volkeys.h). GPL-2.0-or-later.
#include "volkeys.h"
#include <stdio.h>
#include <string.h>
#include "pin_abi.h"

// ---- pure part ------------------------------------------------------------------
int volkeys_keys_tick(struct vk_keys *k, uint32_t now, const int presses[VK_N], const int down[VK_N],
                      uint8_t *acts, int max)
{
    int n = 0;
    for (int key = 0; key < VK_N; key++) {
        int p = presses[key] < 0 ? 0 : presses[key] > 4 ? 4 : presses[key];   // (a burst between two frames: a few steps, not a jump)
        for (int i = 0; i < p && n < max; i++) acts[n++] = (uint8_t)key;
        if (p) { k->held[key] = down[key] != 0; k->next[key] = now + VK_REPEAT_MS; continue; }
        if (!down[key]) { k->held[key] = 0; continue; }
        if (key == VK_MUTE || !k->held[key]) continue;                   // mute does not repeat
        if ((int32_t)(now - k->next[key]) >= 0 && n < max) { acts[n++] = (uint8_t)key; k->next[key] = now + VK_RATE_MS; }
    }
    return n;
}

void volkeys_apply(struct vk_level *l, int act)
{
    if (act == VK_MUTE) { l->muted = !l->muted; return; }
    if (act != VK_UP && act != VK_DOWN) return;
    l->muted = 0;
    int pct = l->pct < 0 ? 0 : l->pct > 100 ? 100 : l->pct;
    if (act == VK_UP) pct = (pct / VK_STEP + 1) * VK_STEP;                 // 62 -> 65, 60 -> 65
    else pct = ((pct + VK_STEP - 1) / VK_STEP - 1) * VK_STEP;              // 62 -> 60, 60 -> 55
    l->pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
}

uint32_t volkeys_gain(int pct)
{
    if (pct <= 0) return 0;
    if (pct >= 100) return 65536;
    return (uint32_t)(((uint64_t)pct * (uint64_t)pct * 65536 + 5000) / 10000);
}

int volkeys_pick(const struct vk_cand *c, int n)
{
    int best = -1;
    for (int i = 0; i < n; i++)
        if (c[i].eligible && c[i].playing && (best < 0 || c[i].since > c[best].since)) best = i;
    return best;
}

void volkeys_title(char *out, size_t n, const char *name, const struct vk_level *l)
{
    if (!n) return;
    char v[8];
    if (l->muted) snprintf(v, sizeof v, "muted");
    else snprintf(v, sizeof v, "%d%%", l->pct < 0 ? 0 : l->pct > 100 ? 100 : l->pct);
    if (name && name[0]) snprintf(out, n, "%s \xC2\xB7 %s", name, v);
    else snprintf(out, n, "Volume %s", v);
}

int volkeys_kbd_key(unsigned u)
{
    return u == 0x80 ? VK_UP : u == 0x81 ? VK_DOWN : u == 0x7F ? VK_MUTE : -1;
}

void volkeys_fold(char *o, size_t n, const char *in)
{
    static const char fold[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";   // U+00C0..U+00FF
    if (!n) return;
    size_t k = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    while (*p && k + 1 < n) {
        unsigned c = *p++;
        if (c >= 0x80) {
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            unsigned u = c & (more == 3 ? 0x07 : more == 2 ? 0x0F : 0x1F);
            for (int i = 0; i < more && (*p & 0xC0) == 0x80; i++) u = (u << 6) | (*p++ & 0x3F);
            if (more && u == 0xB7) {                         // the middle dot: kept as UTF-8 (the fonts draw it)
                if (k + 2 >= n) break;
                o[k++] = (char)0xC2; o[k++] = (char)0xB7;
                continue;
            }
            c = !more ? '?' : u == 0x2019 || u == 0x2018 ? '\'' : u == 0x201C || u == 0x201D ? '"' :
                u == 0x2013 || u == 0x2014 ? '-' : u == 0x2026 ? '.' : u >= 0xC0 && u <= 0xFF ? (unsigned char)fold[u - 0xC0] : '?';
        } else if (c < 0x20) c = ' ';
        o[k++] = (char)c;
    }
    o[k] = 0;
}

void volkeys_np_line(char *out, size_t n, const char *artist, const char *title)
{
    if (!n) return;
    char a[VK_NP_ARTIST * 3 + 8], t[160];
    volkeys_fold(a, sizeof a, artist);
    volkeys_fold(t, sizeof t, title);
    size_t al = strlen(a);
    if (al > VK_NP_ARTIST && t[0]) {                        // a long artist leaves room for the title
        size_t cut = VK_NP_ARTIST - 3;
        while (cut && a[cut - 1] == ' ') cut--;
        memcpy(a + cut, "...", 4);
    }
    if (a[0] && t[0]) snprintf(out, n, "%s - %s", a, t);
    else snprintf(out, n, "%s", a[0] ? a : t);
}

int volkeys_kbd_media(unsigned u) { return u >= 0xE8 && u <= 0xEB ? (int)(u - 0xE8) : -1; }

uint32_t volkeys_media_cmd(int mk)
{
    static const uint32_t cmd[MK_N] = { PIN_MEDIA_CMD_TOGGLE, PIN_MEDIA_CMD_STOP, PIN_MEDIA_CMD_PREV, PIN_MEDIA_CMD_NEXT };
    return mk >= 0 && mk < MK_N ? cmd[mk] : 0;
}

// ---- kernel part -------------------------------------------------------------------
#ifndef VOLKEYS_HOST
#include "kernel.h"
#include "hidkeys.h"
#include "audio.h"
#include "media.h"
#include "toast.h"
#include "os_settings.h"
#include "loader.h"
#include "loader_int.h"
#include "games.h"
#include "storage_int.h"

extern struct prog progs[SLOT_COUNT];                 // loader.c

static int vk_of_hk(int hk) { return hk == HK_VOL_UP ? VK_UP : hk == HK_VOL_DOWN ? VK_DOWN : hk == HK_MUTE ? VK_MUTE : -1; }

// Consumer-page keys: counted on whichever core read the report; the
// foreground takes the counts each frame (as homekey.c does for AC Home).
static uint32_t usage_presses[VK_N];
void volkeys_usage(int hk, int down)
{
    int k = vk_of_hk(hk);
    if (k >= 0 && down) __atomic_add_fetch(&usage_presses[k], 1, __ATOMIC_RELEASE);
}

// Keyboard-page keys from boot reports (abi.c's poll_input, the mini-dash).
static int kbd_level[VK_N], kbd_presses[VK_N];
static int mk_level[MK_N], mk_presses[MK_N];          // the transport keys, the same way
void volkeys_kbd_report(const unsigned char r[8])
{
    int now[VK_N] = { 0 }, mk[MK_N] = { 0 };
    for (int i = 2; i < 8; i++) {
        int k = volkeys_kbd_key(r[i]), m = volkeys_kbd_media(r[i]);
        if (k >= 0) now[k] = 1;
        if (m >= 0) mk[m] = 1;
    }
    for (int k = 0; k < VK_N; k++) {
        if (now[k] && !kbd_level[k]) kbd_presses[k]++;
        kbd_level[k] = now[k];
    }
    for (int m = 0; m < MK_N; m++) {
        if (mk[m] && !mk_level[m]) mk_presses[m]++;
        mk_level[m] = mk[m];
    }
}

// Transport keys -> the active media session, as the mini-dash's buttons
// (no session: nothing happens). Consumer-page presses are hidkeys.c's
// counters, taken here each frame.
static void media_keys(void)
{
    static const int hk[MK_N] = { HK_PLAY_PAUSE, HK_STOP, HK_PREV, HK_NEXT };
    static uint32_t seen[MK_N];
    static int primed;
    for (int m = 0; m < MK_N; m++) {
        uint32_t c = hidkeys_presses(hk[m]);
        int n = primed ? (int)(c - seen[m]) : 0;            // (presses before the first frame are old news)
        seen[m] = c;
        n += mk_presses[m];
        mk_presses[m] = 0;
        if (n > 4) n = 4;                                   // a burst between two frames: a few, not a flood
        for (int i = 0; i < n; i++) {
            int r = media_send(0, 1, PIN_MEDIA_SRC_KEY, volkeys_media_cmd(m), 0, 0, 0);
            st_log("volkeys: media key %s -> %d", m == MK_PLAY_PAUSE ? "play/pause" : m == MK_STOP ? "stop" :
                   m == MK_PREV ? "previous" : "next", r);
        }
    }
    primed = 1;
}

// The card's second line: what app (NULL = the active session) plays, while it plays.
static void np_body(const char *app, char *out, size_t n)
{
    out[0] = 0;
    struct pin_media_status st;
    memset(&st, 0, sizeof st);
    st.size = sizeof st;                                    // (no art wanted)
    if (media_get(app, &st, read_cntpct() * 1000000ULL / read_cntfrq()) != 0) return;
    if (st.state != PIN_MEDIA_PLAYING && st.state != PIN_MEDIA_BUFFERING) return;
    volkeys_np_line(out, n, st.artist, st.title);
}

// Per program slot: when it started playing, and the volume the keys gave it.
static struct {
    char id[72];
    int playing;
    uint64_t since;
    struct vk_level lv;               // gain for a non-media owner only
} S[SLOT_COUNT];
static uint64_t seq;
static struct vk_keys keys;
static int master_muted, master_applied = -1;
static int sticky_slot = -1;
static uint32_t sticky_until;

static int eligible(const struct prog *p)
{
    if (p->state != PROG_RUNNING && p->state != PROG_PARKED) return 0;
    if (p->slot == SLOT_SHELL || p->app_type == PIN_APP_SHELL || p->app_type == PIN_APP_ENGINE) return 0;
    if (p->slot == SLOT_GAME && p->app_type != PIN_APP_APP) return 0;  // a game (microapps, savers and background instances are not)
    return 1;
}
static int playing(const struct prog *p)
{
    uint32_t st;
    if (media_owner_status(p, &st, 0, 0) == 0 && st == PIN_MEDIA_PLAYING) return 1;
    return ax_owner_streaming(p);
}
static void track(void)
{
    for (int s = 0; s < SLOT_COUNT; s++) {
        const struct prog *p = &progs[s];
        int e = eligible(p);
        if (!e || strcmp(S[s].id, p->id)) {               // another program (or none): it starts at full volume
            memset(&S[s], 0, sizeof S[s]);
            S[s].lv.pct = 100;
            if (e) snprintf(S[s].id, sizeof S[s].id, "%s", p->id);
            if (sticky_slot == s) sticky_slot = -1;
        }
        if (!e) continue;
        int pl = playing(p);
        if (pl && !S[s].playing) S[s].since = ++seq;
        S[s].playing = pl;
    }
}

static void master_apply(void)
{
    int g = master_muted ? 0 : (int)((volkeys_gain(os_settings_volume()) + 128) >> 8);   // 0..256
    if (g == master_applied) return;
    audio_set_master(g);
    master_applied = g;
}

static void name_of(const struct prog *p, char *out, size_t n)
{
    out[0] = 0;
    int gi = games_find(p->id);
    static game_info_t gi_;                              // (large: not on the stack)
    if (gi >= 0 && !games_internal(gi, &gi_, 0, 0, 0)) snprintf(out, n, "%s", gi_.title);
    if (!out[0]) {                                       // no title: the last part of its id
        const char *d = strrchr(p->id, '.');
        snprintf(out, n, "%s", d && d[1] ? d + 1 : p->id);
    }
}

// Keep the bus current even if the owner changes or playback is paused.
// No mixer work on unchanged frames, and no nested media/audio locks.
static void media_apply(void)
{
    static int last = -1;
    int gain = media_volume();
    if (gain != last) { ax_media_volume((uint32_t)gain); last = gain; }
}

void volkeys_frame(void)
{
    uint32_t now = (uint32_t)(read_cntpct() * 1000ULL / read_cntfrq());
    int presses[VK_N], down[VK_N];
    static const int hk[VK_N] = { HK_VOL_UP, HK_VOL_DOWN, HK_MUTE };
    for (int k = 0; k < VK_N; k++) {
        presses[k] = (int)__atomic_exchange_n(&usage_presses[k], 0, __ATOMIC_ACQ_REL) + kbd_presses[k];
        kbd_presses[k] = 0;
        down[k] = hidkeys_down(hk[k]) || kbd_level[k];
    }
    track();
    media_apply();
    master_apply();                                      // (the stored volume, once the settings file is read)
    media_keys();
    uint8_t acts[8];
    int n = volkeys_keys_tick(&keys, now, presses, down, acts, 8);
    if (!n) return;

    // the target: the one pressed for a moment ago, else the newest player, else the master
    int s = -1;
    if (sticky_slot >= 0 && (int32_t)(sticky_until - now) > 0 && eligible(&progs[sticky_slot])) s = sticky_slot;
    if (s < 0) {
        struct vk_cand c[SLOT_COUNT];
        for (int i = 0; i < SLOT_COUNT; i++) { c[i].eligible = eligible(&progs[i]); c[i].playing = S[i].playing; c[i].since = S[i].since; }
        s = volkeys_pick(c, SLOT_COUNT);
    }
    sticky_slot = s;
    sticky_until = now + VK_STICKY_MS;

    char name[64], title[96], body[96];
    if (s < 0) {
        struct vk_level m = { os_settings_volume(), master_muted };
        for (int i = 0; i < n; i++) volkeys_apply(&m, acts[i]);
        master_muted = m.muted;
        os_settings_set_volume(m.pct);                  // saved by os_settings_poll
        master_apply();
        volkeys_title(title, sizeof title, 0, &m);
        np_body(0, body, sizeof body);                  // a game's (or a paused app's) music: still say what plays
        toast_volume("", title, body, m.muted ? -1 : m.pct);
        st_log("volkeys: master %d%%%s", m.pct, m.muted ? " muted" : "");
        return;
    }
    struct vk_level level;
    if (media_owner_session(&progs[s])) {
        int gain = os_settings_media_volume();
        level = (struct vk_level){ (gain * 100 + 32768) / 65536, media_is_muted() };
        for (int i = 0; i < n; i++) {
            volkeys_apply(&level, acts[i]);
            if (acts[i] != VK_MUTE) gain = (level.pct * 65536 + 50) / 100;
        }
        media_set_level(gain, level.muted);
        media_apply();
        snprintf(name, sizeof name, "Media");
    } else {
        for (int i = 0; i < n; i++) volkeys_apply(&S[s].lv, acts[i]);
        level = S[s].lv;
        ax_owner_volume(&progs[s], level.muted ? 0 : volkeys_gain(level.pct), 20);
        name_of(&progs[s], name, sizeof name);
    }
    volkeys_title(title, sizeof title, name, &level);
    np_body(progs[s].id, body, sizeof body);
    toast_volume(progs[s].id, title, body, level.muted ? -1 : level.pct);
    st_log("volkeys: %s %d%%%s", progs[s].id, level.pct, level.muted ? " muted" : "");
}

void volkeys_media_step(int32_t delta)
{
    if (media_step_volume(delta) != 0) return;
    media_apply();
    struct vk_level l = { (media_volume() * 100 + 32768) / 65536, 0 };
    char title[96], body[96];
    const char *app = media_active_app();
    volkeys_title(title, sizeof title, "Media", &l);
    np_body(0, body, sizeof body);
    toast_volume(app ? app : "", title, body, l.pct);
}
#endif
