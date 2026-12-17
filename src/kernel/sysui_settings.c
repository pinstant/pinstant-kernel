// sysui_settings.c - the mini-dash's Settings tab: OS settings that apply to
// every game and app (docs/performance-overlay.md). One table: a new OS
// setting is a row here plus its field in os_settings.[ch]. The tab, focus
// and the choice picker are sysui.c's. GPL-2.0-or-later.
#include "sysui_int.h"
#include "os_settings.h"
#include "sysui_draw.h"
#include <stdio.h>

extern const struct su_page su_page_homekeys;

static int  perf_level_get(void) { return os_settings_perf_level(); }
static void perf_level_set(int v) { os_settings_set_perf_level(v); }
static int  perf_corner_get(void) { return os_settings_perf_corner(); }
static void perf_corner_set(int v) { os_settings_set_perf_corner(v); }
// Which keyboard keys are the console's Home button (docs/home-key.md).
// Off | On; the last one that is on stays on.
// A list of toggles; A switches the focused one. The last one that is on
// stays on (os_settings_set_home_key), and the page says so.
static const struct { const char *label, *note; } home_rows[OS_HOME_BUILTINS] = {
    [OS_HOME_WINDOWS]   = { "Windows key", "Tap it on its own" },
    [OS_HOME_EDIT_HOME] = { "Home key", "Often Fn + Left" },
    [OS_HOME_AC_HOME]   = { "House key", "The key with a house on it" },
};
static int home_focus, home_refused;
static int home_count(void)
{
    int n = 0;
    for (int w = 0; w < OS_HOME_BUILTINS; w++) n += os_settings_home_key(w);
    return n;
}
static void homekeys_enter(void) { home_focus = 0; home_refused = 0; }
static void homekeys_input(unsigned nav, int ch)
{
    (void)ch;
    su_list_nav(nav, &home_focus, OS_HOME_BUILTINS);
    if (nav & (SU_UP | SU_DOWN)) home_refused = 0;
    if (nav & SU_BACK) { su_pop(); return; }
    if (nav & SU_OK) {
        home_refused = os_settings_set_home_key(home_focus, !os_settings_home_key(home_focus)) == -2;
        su_dirty();
    }
}
static void homekeys_draw(struct surf *s, long t)
{
    (void)t;
    su_header(s, "SETTINGS", "Home button keys");
    int y = su_para(s, &sysui_f_small, SU_MX, SU_TOP, SU_PW - 2 * SU_MX, 26,
                    "Keyboard keys that open this panel, like the Home button on a controller. Hold one to go to the dashboard.", SU_MIST) + 24;
    for (int w = 0; w < OS_HOME_BUILTINS; w++) {
        char label[64];
        snprintf(label, sizeof label, "%s", home_rows[w].label);
        y = su_row(s, y, label, os_settings_home_key(w) ? "On" : "Off", home_focus == w, 0);
    }
    su_para(s, &sysui_f_small, SU_MX, y + 8, SU_PW - 2 * SU_MX, 26,
            home_refused ? "One key has to stay on, or a keyboard could not open this panel."
                         : home_rows[home_focus].note, home_refused ? SU_WARNING : SU_MIST);
    su_hints(s, "[A|Enter] Switch [B|Esc] Back");
}
static unsigned homekeys_sig(void) { return os_settings_generation(); }
const struct su_page su_page_homekeys = { "Home button keys", homekeys_enter, homekeys_input, homekeys_draw, homekeys_sig, 0, 0 };

// The muffle (docs/audio-filter.md): the stored value is a number; a row
// shows the nearest choice. A change is heard at once on a muffled game.
void audio_filter_settings_apply(void) __attribute__((weak));   // audio_filter_ctl.c (absent in the host UI test)
static const int muffle_hz[] = { 150, 200, 300, 400, 600, 1000 };
static const int muffle_db[] = { 3, 6, 9, 12, 18 };
static const int muffle_ms[] = { 100, 200, 300, 500, 1000 };
static int nearest(int v, const int *t, int n)
{
    int best = 0;
    for (int i = 1; i < n; i++) if ((v > t[i] ? v - t[i] : t[i] - v) < (v > t[best] ? v - t[best] : t[best] - v)) best = i;
    return best;
}
static void muffle_set(int on, int hz, int db, int ms)
{
    os_settings_set_muffle(on, hz, db, ms);
    if (audio_filter_settings_apply) audio_filter_settings_apply();
}
static int  muffle_on_get(void) { return os_settings_muffle_minidash(); }
static void muffle_on_set(int v) { muffle_set(v != 0, -1, -1, -1); }
static int  muffle_hz_get(void) { struct os_settings s; os_settings_get(&s); return nearest(s.muffle_hz, muffle_hz, 6); }
static void muffle_hz_set(int v) { if (v >= 0 && v < 6) muffle_set(-1, muffle_hz[v], -1, -1); }
static int  muffle_db_get(void) { struct os_settings s; os_settings_get(&s); return nearest(s.muffle_db, muffle_db, 5); }
static void muffle_db_set(int v) { if (v >= 0 && v < 5) muffle_set(-1, -1, muffle_db[v], -1); }
static int  muffle_ms_get(void) { struct os_settings s; os_settings_get(&s); return nearest(s.muffle_ramp_ms, muffle_ms, 5); }
static void muffle_ms_set(int v) { if (v >= 0 && v < 5) muffle_set(-1, -1, -1, muffle_ms[v]); }

// Choice labels follow the contextual tabs' format: 2 to 8 labels, "|" apart,
// under 64 bytes in all (pin_context_tab.h). Index = the stored value.
static const struct su_setting settings[] = {
    { "Performance overlay", "Off|FPS|FPS and graph|Details|Everything", perf_level_get, perf_level_set, 0 },
    { "Overlay position", "Top left|Top right|Bottom left|Bottom right", perf_corner_get, perf_corner_set, 0 },
    { "Home button keys", "None|1 key|2 keys|3 keys", home_count, 0, &su_page_homekeys },
    { "Muffle game sound here", "Off|On", muffle_on_get, muffle_on_set, 0 },
    { "Muffle tone", "150 Hz|200 Hz|300 Hz|400 Hz|600 Hz|1 kHz", muffle_hz_get, muffle_hz_set, 0 },
    { "Muffle level", "-3 dB|-6 dB|-9 dB|-12 dB|-18 dB", muffle_db_get, muffle_db_set, 0 },
    { "Muffle fade", "100 ms|200 ms|300 ms|500 ms|1 s", muffle_ms_get, muffle_ms_set, 0 },
    { "Game layout", "Behind panel|Beside panel", os_settings_game_beside, os_settings_set_game_beside, 0 },
};

int su_settings_count(void) { return (int)(sizeof settings / sizeof settings[0]); }
const struct su_setting *su_settings_at(int i) { return i >= 0 && i < su_settings_count() ? &settings[i] : 0; }
unsigned su_settings_sig(void) { return os_settings_generation() * 2654435761u; }
