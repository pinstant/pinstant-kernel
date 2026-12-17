// os_settings.c - OS-level settings (os_settings.h): parse / format and the
// live values. The file I/O is os_settings_store.c. GPL-2.0-or-later.
#include "os_settings.h"
#include "../lib/json.h"
#include <stdio.h>
#include <string.h>

static const char *const level_names[PERF_LEVELS] = { "off", "fps", "graph", "detail", "full" };
static const char *const corner_names[PERF_CORNERS] = { "top-left", "top-right", "bottom-left", "bottom-right" };

const char *os_settings_level_name(int l) { return l >= 0 && l < PERF_LEVELS ? level_names[l] : ""; }
const char *os_settings_corner_name(int c) { return c >= 0 && c < PERF_CORNERS ? corner_names[c] : ""; }

// The built-in home keys as list entries (the Windows key is two usages).
static const struct { struct os_home_key k[2]; int n; } home_builtin[OS_HOME_BUILTINS] = {
    [OS_HOME_WINDOWS]   = { { { 7, 0xE3, OS_HOME_TAP }, { 7, 0xE7, OS_HOME_TAP } }, 2 },
    [OS_HOME_EDIT_HOME] = { { { 7, 0x4A, OS_HOME_PRESS } }, 1 },
    [OS_HOME_AC_HOME]   = { { { 12, 0x223, OS_HOME_PRESS } }, 1 },
};
static int home_at(const struct os_settings *s, const struct os_home_key *k)
{
    for (int i = 0; i < s->n_home_keys; i++)
        if (s->home_keys[i].page == k->page && s->home_keys[i].usage == k->usage) return i;
    return -1;
}
static int home_has(const struct os_settings *s, int which)
{
    for (int j = 0; j < home_builtin[which].n; j++) if (home_at(s, &home_builtin[which].k[j]) < 0) return 0;
    return 1;
}
static void home_remove(struct os_settings *s, int which)
{
    for (int j = 0; j < home_builtin[which].n; j++) {
        int i = home_at(s, &home_builtin[which].k[j]);
        if (i < 0) continue;
        for (; i + 1 < s->n_home_keys; i++) s->home_keys[i] = s->home_keys[i + 1];
        s->n_home_keys--;
    }
}
static void home_add(struct os_settings *s, int which)
{
    for (int j = 0; j < home_builtin[which].n; j++)
        if (home_at(s, &home_builtin[which].k[j]) < 0 && s->n_home_keys < OS_HOME_KEYS_MAX)
            s->home_keys[s->n_home_keys++] = home_builtin[which].k[j];
}

void os_settings_defaults(struct os_settings *s, int devmode)
{
    s->perf_level = devmode ? PERF_LEVEL_FPS : PERF_LEVEL_OFF;
    s->game_beside = 0;
    s->perf_corner = PERF_CORNER_TOP_RIGHT;
    s->n_home_keys = 0; s->home_keys_set = 0;
    for (int w = 0; w < OS_HOME_BUILTINS; w++) home_add(s, w);
    s->muffle_minidash = 1;
    s->muffle_hz = 300;
    s->muffle_db = 6;
    s->muffle_ramp_ms = 300;
    s->media_volume = 65536;
    s->volume = 100;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int name_index(const char *v, const char *const *names, int n)
{
    for (int i = 0; i < n; i++) if (!strcmp(v, names[i])) return i;
    return -1;
}

int os_settings_parse(const char *js, size_t n, struct os_settings *out)
{
    json_tok_t t[128];
    if (!js || !n) return -1;
    int nt = json_parse(js, n, t, 128);
    if (nt <= 0 || t[0].type != JSON_OBJ) return -1;
    int fit = json_obj_get(js, t, nt, 0, "game_beside"), beside;
    if (fit >= 0 && json_bool(js, &t[fit], &beside) == 0) out->game_beside = beside != 0;
    int po = json_obj_get(js, t, nt, 0, "performance_overlay");
    if (po >= 0 && t[po].type == JSON_OBJ) {
        char v[24];
        int k;
        if (json_get_str(js, t, nt, po, "level", v, sizeof v) >= 0 && (k = name_index(v, level_names, PERF_LEVELS)) >= 0)
            out->perf_level = k;
        if (json_get_str(js, t, nt, po, "corner", v, sizeof v) >= 0 && (k = name_index(v, corner_names, PERF_CORNERS)) >= 0)
            out->perf_corner = k;
    }
    // "home_keys": [ { "page": 7, "usage": 227, "mode": "tap" }, ... ]. A list
    // replaces the defaults whole (an empty one means none); entries that
    // are not understood are skipped.
    int hk = json_obj_get(js, t, nt, 0, "home_keys");
    if (hk >= 0 && t[hk].type == JSON_ARR) {
        out->n_home_keys = 0; out->home_keys_set = 1;
        for (int i = 0, e; (e = json_arr_get(t, nt, hk, i)) >= 0 && out->n_home_keys < OS_HOME_KEYS_MAX; i++) {
            int64_t page = 0, usage = 0;
            char mode[12] = "press";
            if (t[e].type != JSON_OBJ || json_get_int(js, t, nt, e, "page", &page) < 0 || json_get_int(js, t, nt, e, "usage", &usage) < 0) continue;
            json_get_str(js, t, nt, e, "mode", mode, sizeof mode);
            if (page <= 0 || page > 0xFFFF || usage <= 0 || usage > 0xFFFF) continue;
            struct os_home_key k = { (uint16_t)page, (uint16_t)usage, !strcmp(mode, "tap") ? OS_HOME_TAP : OS_HOME_PRESS };
            if (home_at(out, &k) < 0) out->home_keys[out->n_home_keys++] = k;
        }
    }
    int am = json_obj_get(js, t, nt, 0, "audio_muffle");
    if (am >= 0 && t[am].type == JSON_OBJ) {
        int64_t n;
        int b, m = json_obj_get(js, t, nt, am, "minidash");
        if (m >= 0 && json_bool(js, &t[m], &b) == 0) out->muffle_minidash = b != 0;
        if (json_get_int(js, t, nt, am, "cutoff_hz", &n) == 0 && n >= OS_MUFFLE_HZ_MIN && n <= OS_MUFFLE_HZ_MAX) out->muffle_hz = (int)n;
        if (json_get_int(js, t, nt, am, "gain_db", &n) == 0 && n <= 0 && n >= -OS_MUFFLE_DB_MAX) out->muffle_db = (int)-n;
        if (json_get_int(js, t, nt, am, "ramp_ms", &n) == 0 && n >= OS_MUFFLE_RAMP_MIN && n <= OS_MUFFLE_RAMP_MAX) out->muffle_ramp_ms = (int)n;
    }
    int au = json_obj_get(js, t, nt, 0, "audio");
    if (au >= 0 && t[au].type == JSON_OBJ) {
        int64_t n;
        if (json_get_int(js, t, nt, au, "media_volume", &n) == 0 && n >= 0 && n <= 65536) out->media_volume = (int)n;
        if (json_get_int(js, t, nt, au, "volume", &n) == 0 && n >= 0 && n <= 100) out->volume = (int)n;
    }
    return 0;
}

int os_settings_format(const struct os_settings *s, char *out, size_t n)
{
    int k = snprintf(out, n, "{\n  \"version\": 1,\n  \"performance_overlay\": { \"level\": \"%s\", \"corner\": \"%s\" },\n"
                     "  \"game_beside\": %s,\n"
                     "  \"audio_muffle\": { \"minidash\": %s, \"cutoff_hz\": %d, \"gain_db\": %d, \"ramp_ms\": %d },\n"
                     "  \"audio\": { \"volume\": %d, \"media_volume\": %d },\n  \"home_keys\": [",
                     os_settings_level_name(s->perf_level), os_settings_corner_name(s->perf_corner),
                     s->game_beside ? "true" : "false",
                     s->muffle_minidash ? "true" : "false", clampi(s->muffle_hz, OS_MUFFLE_HZ_MIN, OS_MUFFLE_HZ_MAX),
                     -clampi(s->muffle_db, 0, OS_MUFFLE_DB_MAX), clampi(s->muffle_ramp_ms, OS_MUFFLE_RAMP_MIN, OS_MUFFLE_RAMP_MAX),
                     clampi(s->volume, 0, 100), clampi(s->media_volume, 0, 65536));
    for (int i = 0; i < s->n_home_keys && k > 0 && (size_t)k < n; i++)
        k += snprintf(out + k, n - (size_t)k, "%s\n    { \"page\": %u, \"usage\": %u, \"mode\": \"%s\" }", i ? "," : "",
                      s->home_keys[i].page, s->home_keys[i].usage, s->home_keys[i].mode == OS_HOME_TAP ? "tap" : "press");
    if (k > 0 && (size_t)k < n) k += snprintf(out + k, n - (size_t)k, "%s]\n}\n", s->n_home_keys ? "\n  " : "");
    return k > 0 && (size_t)k < n ? k : -1;
}

// ---- live state ---------------------------------------------------------------
// Single ints, read anywhere: the overlay on the display path, the mini-dash,
// the network core's hint. Only the foreground writes level / corner / stored.
static int cur_beside, cur_level, cur_corner = PERF_CORNER_TOP_RIGHT, stored, devmode_hint;
static int cur_muffle_on = 1, cur_muffle_hz = 300, cur_muffle_db = 6, cur_muffle_ramp = 300;
static int cur_media_volume = 65536, media_volume_user;
static int cur_volume = 100, volume_user, load_done;   // volume_user: chosen here (not from the file)
static uint32_t generation;
// Home keys: the list is the foreground's (the mini-dash edits it, the store
// reads it); other cores read only the built-ins' bits.
static struct os_settings home_list;             // n_home_keys / home_keys only
static int home_bits = (1 << OS_HOME_BUILTINS) - 1, home_init;
static void home_sync(void)
{
    int b = 0;
    for (int w = 0; w < OS_HOME_BUILTINS; w++) if (home_has(&home_list, w)) b |= 1 << w;
    __atomic_store_n(&home_bits, b, __ATOMIC_RELEASE);
}
static void home_ready(void)
{
    if (home_init) return;
    home_init = 1;
    for (int w = 0; w < OS_HOME_BUILTINS; w++) home_add(&home_list, w);
}
int os_settings_home_key(int which)
{
    return which >= 0 && which < OS_HOME_BUILTINS && (__atomic_load_n(&home_bits, __ATOMIC_ACQUIRE) >> which & 1);
}

static void bump(void) { __atomic_add_fetch(&generation, 1, __ATOMIC_RELEASE); }
uint32_t os_settings_generation(void) { return __atomic_load_n(&generation, __ATOMIC_ACQUIRE); }
int os_settings_stored(void) { return __atomic_load_n(&stored, __ATOMIC_ACQUIRE); }

int os_settings_perf_level(void)
{
    if (__atomic_load_n(&stored, __ATOMIC_ACQUIRE)) return __atomic_load_n(&cur_level, __ATOMIC_ACQUIRE);
    return __atomic_load_n(&devmode_hint, __ATOMIC_ACQUIRE) ? PERF_LEVEL_FPS : PERF_LEVEL_OFF;
}
int os_settings_perf_corner(void) { return __atomic_load_n(&cur_corner, __ATOMIC_ACQUIRE); }

void os_settings_get(struct os_settings *out)
{
    out->perf_level = os_settings_perf_level();
    out->game_beside = os_settings_game_beside();
    out->perf_corner = os_settings_perf_corner();
    home_ready();
    out->n_home_keys = home_list.n_home_keys; out->home_keys_set = 1;
    memcpy(out->home_keys, home_list.home_keys, sizeof out->home_keys);
    out->muffle_minidash = __atomic_load_n(&cur_muffle_on, __ATOMIC_ACQUIRE);
    out->muffle_hz = __atomic_load_n(&cur_muffle_hz, __ATOMIC_ACQUIRE);
    out->muffle_db = __atomic_load_n(&cur_muffle_db, __ATOMIC_ACQUIRE);
    out->muffle_ramp_ms = __atomic_load_n(&cur_muffle_ramp, __ATOMIC_ACQUIRE);
    out->media_volume = os_settings_media_volume();
    out->volume = __atomic_load_n(&cur_volume, __ATOMIC_ACQUIRE);
}
int os_settings_muffle_minidash(void) { return __atomic_load_n(&cur_muffle_on, __ATOMIC_ACQUIRE); }

// The first choice freezes the other member at what was showing, so the file
// always holds a complete, explicit state.
static void adopt(void)
{
    if (__atomic_load_n(&stored, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&cur_level, os_settings_perf_level(), __ATOMIC_RELEASE);
    __atomic_store_n(&stored, 1, __ATOMIC_RELEASE);
}

int os_settings_set_perf_level(int level)
{
    if (level < 0 || level >= PERF_LEVELS) return -1;
    adopt();
    __atomic_store_n(&cur_level, level, __ATOMIC_RELEASE);
    bump();
    return 0;
}

int os_settings_game_beside(void) { return __atomic_load_n(&cur_beside, __ATOMIC_ACQUIRE); }
void os_settings_set_game_beside(int on)
{
    adopt();
    __atomic_store_n(&cur_beside, on != 0, __ATOMIC_RELEASE);
    bump();
}

int os_settings_set_perf_corner(int corner)
{
    if (corner < 0 || corner >= PERF_CORNERS) return -1;
    adopt();
    __atomic_store_n(&cur_corner, corner, __ATOMIC_RELEASE);
    bump();
    return 0;
}

static void muffle_store(int minidash, int hz, int db, int ramp_ms)
{
    if (minidash >= 0) __atomic_store_n(&cur_muffle_on, minidash != 0, __ATOMIC_RELEASE);
    if (hz >= 0) __atomic_store_n(&cur_muffle_hz, clampi(hz, OS_MUFFLE_HZ_MIN, OS_MUFFLE_HZ_MAX), __ATOMIC_RELEASE);
    if (db >= 0) __atomic_store_n(&cur_muffle_db, clampi(db, 0, OS_MUFFLE_DB_MAX), __ATOMIC_RELEASE);
    if (ramp_ms >= 0) __atomic_store_n(&cur_muffle_ramp, clampi(ramp_ms, OS_MUFFLE_RAMP_MIN, OS_MUFFLE_RAMP_MAX), __ATOMIC_RELEASE);
}
void os_settings_set_muffle(int minidash, int hz, int db, int ramp_ms)
{
    adopt();
    muffle_store(minidash, hz, db, ramp_ms);
    bump();
}

int os_settings_media_volume(void) { return __atomic_load_n(&cur_media_volume, __ATOMIC_ACQUIRE); }
void os_settings_set_media_volume(int gain)
{
    gain = clampi(gain, 0, 65536);
    if (__atomic_exchange_n(&cur_media_volume, gain, __ATOMIC_ACQ_REL) == gain && media_volume_user) return;
    media_volume_user = 1;
    if (load_done) adopt();
    bump();
}

int os_settings_volume(void) { return __atomic_load_n(&cur_volume, __ATOMIC_ACQUIRE); }
void os_settings_set_volume(int pct)
{
    pct = clampi(pct, 0, 100);
    if (__atomic_exchange_n(&cur_volume, pct, __ATOMIC_ACQ_REL) == pct && volume_user) return;
    volume_user = 1;
    // Before the file is read, a choice here would make the file's other
    // settings lose to the defaults (adopt): wait for it (load_done).
    if (load_done) adopt();
    bump();
}
void os_settings_load_done(void)
{
    if (load_done) return;
    load_done = 1;
    if (!volume_user && !media_volume_user) return;
    adopt();                                       // no file: the volume chosen is the first choice
    bump();                                        // either way it is written
}

int os_settings_set_home_key(int which, int on)
{
    if (which < 0 || which >= OS_HOME_BUILTINS) return -1;
    home_ready();
    if (!!on == home_has(&home_list, which)) return 0;
    if (!on) {
        int others = 0;
        for (int w = 0; w < OS_HOME_BUILTINS; w++) others += w != which && home_has(&home_list, w);
        if (!others) return -2;                    // the last one stays: a keyboard keeps a way to the mini-dash
        home_remove(&home_list, which);
    } else home_add(&home_list, which);
    home_sync();
    adopt();
    bump();
    return 0;
}

void os_settings_devmode_hint(int devmode)
{
    devmode = devmode != 0;
    if (__atomic_exchange_n(&devmode_hint, devmode, __ATOMIC_ACQ_REL) != devmode &&
        !__atomic_load_n(&stored, __ATOMIC_ACQUIRE)) bump();
}

// os_settings_store.c: what the file held becomes the stored choice, unless
// the user chose first (then theirs is kept and written).
int os_settings_adopt_loaded(const struct os_settings *s)
{
    if (os_settings_stored()) return 0;
    if (s->perf_level < 0 || s->perf_level >= PERF_LEVELS || s->perf_corner < 0 || s->perf_corner >= PERF_CORNERS) return 0;
    __atomic_store_n(&cur_level, s->perf_level, __ATOMIC_RELEASE);
    __atomic_store_n(&cur_beside, s->game_beside != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&cur_corner, s->perf_corner, __ATOMIC_RELEASE);
    home_ready();
    if (s->home_keys_set && s->n_home_keys >= 0 && s->n_home_keys <= OS_HOME_KEYS_MAX) {   // no list in the file: the defaults stand
        home_list.n_home_keys = s->n_home_keys;
        memcpy(home_list.home_keys, s->home_keys, sizeof home_list.home_keys);
        home_sync();
    }
    muffle_store(s->muffle_minidash != 0, s->muffle_hz, s->muffle_db, s->muffle_ramp_ms);
    if (!media_volume_user && s->media_volume >= 0 && s->media_volume <= 65536)
        __atomic_store_n(&cur_media_volume, s->media_volume, __ATOMIC_RELEASE);
    if (!volume_user && s->volume >= 0 && s->volume <= 100) __atomic_store_n(&cur_volume, s->volume, __ATOMIC_RELEASE);
    __atomic_store_n(&stored, 1, __ATOMIC_RELEASE);
    bump();
    return 1;
}
