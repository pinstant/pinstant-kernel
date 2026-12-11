// The console Home button on keyboards: the Windows-key clean-tap rule
// (src/kernel/hometap.c) and the stored list of home keys
// (src/kernel/os_settings.c). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "../../src/kernel/hometap.h"
#include "../../src/kernel/os_settings.h"
static int fails;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)
#define LGUI 0x08
#define RGUI 0x80
#define LSHIFT 0x02
static struct hometap s;
static uint8_t out[8];
static int rep(int on, uint8_t mods, uint8_t key, uint32_t t)
{
    uint8_t r[8] = { mods, 0, key, 0, 0, 0, 0, 0 };
    return hometap_report(&s, on, r, out, t);
}
int main(void)
{
    // ---- the tap rule ----
    memset(&s, 0, sizeof s);
    CHECK(!rep(1, LGUI, 0, 1000) && !(out[0] & LGUI), "press: no action yet, and the key is withheld from the system");
    CHECK(rep(1, 0, 0, 1120) == 1 && !out[0], "release within the limit, nothing else touched: a tap, acting on release");
    CHECK(!rep(1, 0, 0, 1130), "one tap, once");
    CHECK(!rep(1, RGUI, 0, 2000) && rep(1, 0, 0, 2100) == 1, "the right Windows key taps too");
    // other keys pressed while it is held: a chord, never a tap, and the system sees the chord whole
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!rep(1, LGUI, 0x08 /* E */, 1050) && (out[0] & LGUI) && out[2] == 0x08, "Win+E: the modifier arrives with the key");
    CHECK(!rep(1, LGUI, 0, 1100) && (out[0] & LGUI), "still shown after the other key is released");
    CHECK(!rep(1, 0, 0, 1150), "a chord's release is not a tap");
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!rep(1, LGUI | LSHIFT, 0, 1050) && (out[0] & LGUI), "another modifier is another key");
    CHECK(!rep(1, 0, 0, 1100), "Win+Shift is not a tap");
    // other keys already held when it goes down: not a tap either
    memset(&s, 0, sizeof s);
    rep(1, 0, 0x04, 1000);
    CHECK(!rep(1, LGUI, 0x04, 1050) && (out[0] & LGUI), "pressed while typing: shown at once");
    CHECK(!rep(1, 0, 0x04, 1100) && !rep(1, 0, 0, 1120), "and never a tap");
    // a long hold: shown after the limit (so GUI as a held modifier works), and no action on release
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!hometap_tick(&s, 1000 + HOMETAP_MAX_MS), "within the limit nothing changes");
    CHECK(hometap_tick(&s, 1001 + HOMETAP_MAX_MS) == 1, "past the limit the report is sent again");
    CHECK(!rep(1, LGUI, 0, 1001 + HOMETAP_MAX_MS) && (out[0] & LGUI), "now the system sees the key held");
    CHECK(!hometap_tick(&s, 3000), "once");
    CHECK(!rep(1, 0, 0, 3000), "a long hold released is not a tap");
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!rep(1, 0, 0, 1001 + HOMETAP_MAX_MS), "released late without a tick in between: still not a tap");
    // both Windows keys together are a chord
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!rep(1, LGUI | RGUI, 0, 1050) && (out[0] & HOMETAP_GUI) == HOMETAP_GUI && !rep(1, 0, 0, 1100), "left + right: not a tap");
    // released together with another key going down in the same report: not clean
    memset(&s, 0, sizeof s);
    rep(1, LGUI, 0, 1000);
    CHECK(!rep(1, 0, 0x04, 1050), "replaced by another key in one report: not a tap");
    // the choice is off: the key is an ordinary modifier, seen at once, never an action
    memset(&s, 0, sizeof s);
    CHECK(!rep(0, LGUI, 0, 1000) && (out[0] & LGUI) && !rep(0, 0, 0, 1100), "off: passed through untouched");
    // text entry does not change the rule: the Windows key types nothing, so a tap is still Home
    // (the editing Home key is the one that stops being Home in a text field: homekey.c)

    // ---- the stored list ----
    struct os_settings d, p;
    os_settings_defaults(&d, 0);
    CHECK(d.n_home_keys == 4 && !d.home_keys_set, "defaults: Windows left + right, Home, AC Home");
    CHECK(d.home_keys[0].page == 7 && d.home_keys[0].usage == 0xE3 && d.home_keys[0].mode == OS_HOME_TAP &&
          d.home_keys[1].usage == 0xE7 && d.home_keys[2].usage == 0x4A && d.home_keys[2].mode == OS_HOME_PRESS &&
          d.home_keys[3].page == 12 && d.home_keys[3].usage == 0x223, "the default entries");
    CHECK(os_settings_home_key(OS_HOME_WINDOWS) && os_settings_home_key(OS_HOME_EDIT_HOME) && os_settings_home_key(OS_HOME_AC_HOME),
          "no file: all three built-in choices are on");
    // a file from before this setting: the overlay is read, the home keys keep their defaults
    const char *old = "{ \"version\": 1, \"performance_overlay\": { \"level\": \"graph\", \"corner\": \"top-left\" } }";
    os_settings_defaults(&p, 0);
    CHECK(os_settings_parse(old, strlen(old), &p) == 0 && p.perf_level == PERF_LEVEL_GRAPH && !p.home_keys_set && p.n_home_keys == 4,
          "an older file leaves the home keys at their defaults");
    CHECK(os_settings_adopt_loaded(&p) == 1 && os_settings_home_key(OS_HOME_WINDOWS) && os_settings_home_key(OS_HOME_AC_HOME), "and adopting it keeps them on");
    // toggles; the last one stays
    CHECK(os_settings_set_home_key(OS_HOME_AC_HOME, 0) == 0 && !os_settings_home_key(OS_HOME_AC_HOME), "house key off");
    CHECK(os_settings_set_home_key(OS_HOME_EDIT_HOME, 0) == 0 && !os_settings_home_key(OS_HOME_EDIT_HOME), "Home key off");
    uint32_t g = os_settings_generation();
    CHECK(os_settings_set_home_key(OS_HOME_WINDOWS, 0) == -2 && os_settings_home_key(OS_HOME_WINDOWS) && os_settings_generation() == g,
          "the last one cannot be turned off, and nothing is written for the attempt");
    CHECK(os_settings_set_home_key(7, 1) == -1, "unknown choice refused");
    // what is written, and that it reads back the same
    char js[1024];
    struct os_settings live, back;
    os_settings_get(&live);
    int n = os_settings_format(&live, js, sizeof js);
    CHECK(n > 0 && strstr(js, "\"home_keys\": [") && strstr(js, "{ \"page\": 7, \"usage\": 227, \"mode\": \"tap\" }") &&
          strstr(js, "{ \"page\": 7, \"usage\": 231, \"mode\": \"tap\" }") && !strstr(js, "\"usage\": 74") && !strstr(js, "\"usage\": 547"),
          "the file lists the keys that are on, as page / usage / mode");
    os_settings_defaults(&back, 0);
    CHECK(os_settings_parse(js, (size_t)n, &back) == 0 && back.home_keys_set && back.n_home_keys == 2 && back.perf_level == live.perf_level,
          "and reads back");
    CHECK(os_settings_set_home_key(OS_HOME_EDIT_HOME, 1) == 0 && os_settings_home_key(OS_HOME_EDIT_HOME), "back on");
    // the format is ready for keys the user defines later: unknown usages are kept, bad entries skipped
    const char *custom = "{ \"home_keys\": [ { \"page\": 7, \"usage\": 71, \"mode\": \"press\" }, { \"page\": 12, \"usage\": 547 },"
                         " { \"page\": 0, \"usage\": 4 }, \"x\", { \"usage\": 9 }, { \"page\": 7, \"usage\": 71 } ] }";
    os_settings_defaults(&p, 0);
    CHECK(os_settings_parse(custom, strlen(custom), &p) == 0 && p.home_keys_set && p.n_home_keys == 2 &&
          p.home_keys[0].usage == 71 && p.home_keys[1].page == 12 && p.home_keys[1].mode == OS_HOME_PRESS,
          "a user-defined usage (Scroll Lock) is kept; invalid and repeated entries are dropped");
    n = os_settings_format(&p, js, sizeof js);
    CHECK(n > 0 && strstr(js, "\"usage\": 71"), "and written back");
    const char *none = "{ \"home_keys\": [] }";
    os_settings_defaults(&p, 0);
    CHECK(os_settings_parse(none, strlen(none), &p) == 0 && p.home_keys_set && p.n_home_keys == 0, "an empty list is a choice of none");
    n = os_settings_format(&p, js, sizeof js);
    CHECK(n > 0 && strstr(js, "\"home_keys\": []"), "written as an empty list");
    CHECK(os_settings_parse("[1]", 3, &p) == -1, "not an object: refused");
    puts(fails ? "home keys: FAILED" : "home keys: tap, chord, held key, long hold, both keys, off; defaults, older file, toggles, last-one rule, round trip, user-defined usages PASS");
    return fails != 0;
}
