// os_settings.h - OS-level settings the mini-dash's Settings tab edits
// (docs/performance-overlay.md). Kernel-internal: no ABI entry. Stored in
// sys:/system/config/os-settings.json. GPL-2.0-or-later.
//
// One table for every OS setting: add a field here, a key in os_settings.c's
// parse/format and a row in sysui_settings.c.
#ifndef OS_SETTINGS_H
#define OS_SETTINGS_H
#include <stddef.h>
#include <stdint.h>

// Performance overlay level (perf_overlay.h draws it).
enum { PERF_LEVEL_OFF = 0, PERF_LEVEL_FPS, PERF_LEVEL_GRAPH, PERF_LEVEL_DETAIL, PERF_LEVEL_FULL, PERF_LEVELS };
enum { PERF_CORNER_TOP_LEFT = 0, PERF_CORNER_TOP_RIGHT, PERF_CORNER_BOTTOM_LEFT, PERF_CORNER_BOTTOM_RIGHT, PERF_CORNERS };

// Keyboard keys that act as the console's Home button (docs/home-key.md).
// The file holds a list of HID usages, so any key can be named; the three
// built-in choices below are the ones the Settings tab offers and the input
// path acts on today.
enum { OS_HOME_PRESS = 0,           // Home while held: short press = mini-dash, hold = dashboard
       OS_HOME_TAP };               // a clean tap only: acts on release, not if chorded or held long
struct os_home_key { uint16_t page, usage; uint8_t mode; };
#define OS_HOME_KEYS_MAX 8
enum { OS_HOME_WINDOWS = 0,         // Windows / Super / GUI, left and right (keyboard page 0xE3, 0xE7), tap
       OS_HOME_EDIT_HOME,           // the editing Home key (keyboard page 0x4A), press
       OS_HOME_AC_HOME,             // the "house" key (consumer page 0x0223, AC Home), press
       OS_HOME_BUILTINS };
// The owner filter's MUFFLED target (docs/audio-filter.md): how a game sounds
// under the dashboard / mini-dash. Limits of the stored values.
#define OS_MUFFLE_HZ_MIN   60
#define OS_MUFFLE_HZ_MAX   8000
#define OS_MUFFLE_DB_MAX   24       // attenuation, dB (stored as "gain_db": -N)
#define OS_MUFFLE_RAMP_MIN 20
#define OS_MUFFLE_RAMP_MAX 2000

struct os_settings {
    int perf_level;                 // PERF_LEVEL_*
    int game_beside;
    int perf_corner;                // PERF_CORNER_*
    int n_home_keys;                // 0..OS_HOME_KEYS_MAX
    struct os_home_key home_keys[OS_HOME_KEYS_MAX];
    int home_keys_set;              // parse: the file had a home_keys list (else the defaults stand)
    int muffle_minidash;            // 1 = a game under the mini-dash is muffled, not muted (default)
    int muffle_hz;                  // low-pass cutoff, Hz (default 300)
    int muffle_db;                  // attenuation, dB (default 6)
    int muffle_ramp_ms;             // default ramp (default 300)
    int media_volume;               // shared media gain, 0..65536
    int volume;                     // master volume, percent 0..100 (default 100; volume keys, volkeys.c)
};

// ---- pure part (test/perf_overlay_host) ---------------------------------
// The values of a console with no stored choice. `devmode` (effective
// developer mode) only picks the default level: FPS, as the developer badge
// showed before this setting existed; otherwise off.
void os_settings_defaults(struct os_settings *s, int devmode);
// 0 = a valid file (out filled; a missing or invalid member keeps its value
// from *out as passed in), -1 = not JSON / not an object (out untouched).
int  os_settings_parse(const char *js, size_t n, struct os_settings *out);
// The file's text; returns its length, or -1 if it does not fit.
int  os_settings_format(const struct os_settings *s, char *out, size_t n);
const char *os_settings_level_name(int level);      // "off" "fps" "graph" "detail" "full"
const char *os_settings_corner_name(int corner);    // "top-left" ...

// ---- live state -----------------------------------------------------------
// Any core may read. The effective values: the stored choice, or the
// defaults for the current developer-mode hint while nothing is stored.
void os_settings_get(struct os_settings *out);
int  os_settings_perf_level(void);
int  os_settings_game_beside(void);
void os_settings_set_game_beside(int on);
int  os_settings_perf_corner(void);
// The user's choice (mini-dash, foreground). Applies at once (the overlay
// reads it at its next display-list build) and is saved by the next poll.
// 0 ok, -1 out of range.
int  os_settings_set_perf_level(int level);
int  os_settings_set_perf_corner(int corner);
// Home keys. `which` is OS_HOME_*: is that built-in choice in the list?
// Any core may read (the keyboard path does, per report).
int  os_settings_home_key(int which);
// The user's toggle (mini-dash, foreground). The last one that is on cannot
// be turned off: -2 (a keyboard would be left with no way to the mini-dash).
int  os_settings_set_home_key(int which, int on);
// The muffle (audio_filter_ctl.c reads them; the mini-dash sets them). A
// negative argument keeps that value; others are clamped to the limits above.
int  os_settings_muffle_minidash(void);
void os_settings_set_muffle(int minidash, int hz, int db, int ramp_ms);
// Master volume, percent 0..100 (the volume keys set it; volkeys.c applies
// it to the mixer). Setting it before the file has been read does not
// replace the file's other settings: they are read, the volume chosen kept.
int  os_settings_media_volume(void);
void os_settings_set_media_volume(int gain);
int  os_settings_volume(void);
void os_settings_set_volume(int pct);
// os_settings_store.c only: the file has been looked at (read or missing).
void os_settings_load_done(void);
// +1 at every visible change (set, load, hint while nothing is stored).
uint32_t os_settings_generation(void);
// 1 once a choice exists (loaded from the file or made by the user).
int  os_settings_stored(void);
// remote.c: effective developer mode changed. Never written to the file and
// never read back by developer mode: it is a default, not a switch.
void os_settings_devmode_hint(int devmode);
// os_settings_store.c only: adopt a parsed file (1 = taken, 0 = the user
// already chose or the values are out of range).
int  os_settings_adopt_loaded(const struct os_settings *s);
// Foreground, at pause points (next to inputdev_settings_poll): loads the
// file once the system key is mounted and saves after a change. At most one
// look per second; no filesystem work under another subsystem's lock.
void os_settings_poll(void);

#endif
