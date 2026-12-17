// Host test of the volume keys' pure part (src/kernel/volkeys.c) and the
// stored master volume (src/kernel/os_settings.c "audio.volume").
// test/volkeys_host/run.sh. GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "volkeys.h"
#include "os_settings.h"
#include "pin_abi.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int tick(struct vk_keys *k, uint32_t now, int pu, int pd, int pm, int du, int dd, int dm, uint8_t *acts)
{
    int presses[VK_N] = { pu, pd, pm }, down[VK_N] = { du, dd, dm };
    return volkeys_keys_tick(k, now, presses, down, acts, 8);
}

static void test_keys(void)
{
    struct vk_keys k = { 0 };
    uint8_t a[8];
    CHECK(tick(&k, 1000, 0, 0, 0, 0, 0, 0, a) == 0, "nothing pressed: nothing");
    CHECK(tick(&k, 1000, 1, 0, 0, 0, 0, 0, a) == 1 && a[0] == VK_UP, "a tap (down and up between frames) is one step");
    CHECK(tick(&k, 1016, 0, 0, 0, 0, 0, 0, a) == 0, "released: no repeat");
    // held: one at once, the first repeat after VK_REPEAT_MS, then every VK_RATE_MS
    CHECK(tick(&k, 2000, 0, 1, 0, 0, 1, 0, a) == 1 && a[0] == VK_DOWN, "press");
    int n = 0;
    for (uint32_t t = 2016; t < 2000 + VK_REPEAT_MS; t += 16) n += tick(&k, t, 0, 0, 0, 0, 1, 0, a);
    CHECK(n == 0, "no repeat before %d ms (%d)", VK_REPEAT_MS, n);
    n = 0;
    for (uint32_t t = 2000 + VK_REPEAT_MS; t < 2000 + VK_REPEAT_MS + 1000; t += 4) n += tick(&k, t, 0, 0, 0, 0, 1, 0, a);
    CHECK(n == 1000 / VK_RATE_MS, "then every %d ms (%d in a second)", VK_RATE_MS, n);
    CHECK(tick(&k, 5000, 0, 0, 0, 0, 0, 0, a) == 0 && tick(&k, 6000, 0, 0, 0, 0, 0, 0, a) == 0, "let go: stops");
    // mute: one toggle per press, never a repeat
    CHECK(tick(&k, 7000, 0, 0, 1, 0, 0, 1, a) == 1 && a[0] == VK_MUTE, "mute");
    n = 0;
    for (uint32_t t = 7016; t < 9000; t += 16) n += tick(&k, t, 0, 0, 0, 0, 0, 1, a);
    CHECK(n == 0, "mute held does not repeat (%d)", n);
    // a burst between two frames: a few steps, capped; both keys
    CHECK(tick(&k, 10000, 9, 2, 0, 0, 0, 0, a) == 6, "burst capped at 4 a key, both keys");
    // the counter wraps (now_ms is 32 bits)
    struct vk_keys w = { 0 };
    CHECK(tick(&w, 0xFFFFFF00u, 1, 0, 0, 1, 0, 0, a) == 1, "press just before the wrap");
    n = 0;
    for (uint32_t t = 0xFFFFFF00u + 16; t != 0xFFFFFF00u + VK_REPEAT_MS + 16; t += 16) n += tick(&w, t, 0, 0, 0, 1, 0, 0, a);
    CHECK(n == 1, "repeat across the wrap (%d)", n);
    printf("  keys: tap, hold with repeat (%d ms, then every %d ms), mute without repeat, bursts capped, clock wrap\n", VK_REPEAT_MS, VK_RATE_MS);
}

static void test_levels(void)
{
    struct vk_level l = { 100, 0 };
    volkeys_apply(&l, VK_UP);
    CHECK(l.pct == 100 && !l.muted, "up at 100 stays 100");
    for (int i = 0; i < 3; i++) volkeys_apply(&l, VK_DOWN);
    CHECK(l.pct == 85, "three down: 85 (%d)", l.pct);
    l.pct = 62; volkeys_apply(&l, VK_UP);   CHECK(l.pct == 65, "62 up: 65 (%d)", l.pct);
    l.pct = 62; volkeys_apply(&l, VK_DOWN); CHECK(l.pct == 60, "62 down: 60 (%d)", l.pct);
    l.pct = 3;  volkeys_apply(&l, VK_DOWN); CHECK(l.pct == 0, "3 down: 0 (%d)", l.pct);
    volkeys_apply(&l, VK_DOWN); CHECK(l.pct == 0, "0 down: 0");
    l.pct = 40; volkeys_apply(&l, VK_MUTE);  CHECK(l.muted && l.pct == 40, "mute keeps the level");
    volkeys_apply(&l, VK_MUTE);              CHECK(!l.muted && l.pct == 40, "mute again: back");
    volkeys_apply(&l, VK_MUTE); volkeys_apply(&l, VK_UP);
    CHECK(!l.muted && l.pct == 45, "up while muted unmutes and steps (%d)", l.pct);
    l.pct = 250; volkeys_apply(&l, VK_DOWN); CHECK(l.pct == 95, "out of range is clamped first (%d)", l.pct);
    // the gain curve: monotonic, ends exact, square law
    CHECK(volkeys_gain(0) == 0 && volkeys_gain(100) == 65536 && volkeys_gain(-5) == 0 && volkeys_gain(300) == 65536, "ends");
    CHECK(volkeys_gain(50) == 16384, "50%% = a quarter (-12 dB): %u", volkeys_gain(50));
    for (int p = 1; p <= 100; p++) CHECK(volkeys_gain(p) > volkeys_gain(p - 1), "monotonic at %d", p);
    // the master's 0..256 scale: every step above 0 is audible (non-zero) and rises
    int last = 0;
    for (int p = VK_STEP; p <= 100; p += VK_STEP) {
        int g = (int)((volkeys_gain(p) + 128) >> 8);
        CHECK(g > last && g <= 256, "master %d%% -> %d", p, g);
        last = g;
    }
    // titles
    char t[96];
    struct vk_level m = { 60, 0 };
    volkeys_title(t, sizeof t, 0, &m);     CHECK(!strcmp(t, "Volume 60%"), "%s", t);
    m.muted = 1; volkeys_title(t, sizeof t, "", &m); CHECK(!strcmp(t, "Volume muted"), "%s", t);
    m.muted = 0; m.pct = 40; volkeys_title(t, sizeof t, "DLNA", &m); CHECK(!strcmp(t, "DLNA \xC2\xB7 40%"), "%s", t);
    m.muted = 1; volkeys_title(t, sizeof t, "Jellyfin", &m); CHECK(!strcmp(t, "Jellyfin \xC2\xB7 muted"), "%s", t);
    volkeys_title(t, 6, "A very long name indeed", &m); CHECK(strlen(t) == 5, "cut to fit");
    // keyboard page usages
    CHECK(volkeys_kbd_key(0x80) == VK_UP && volkeys_kbd_key(0x81) == VK_DOWN && volkeys_kbd_key(0x7F) == VK_MUTE &&
          volkeys_kbd_key(0x4A) < 0 && volkeys_kbd_key(0xE9) < 0, "keyboard page 0x7F..0x81");
    printf("  levels: 5%% steps, clamp, mute toggle, unmute on step, square-law gain (master steps all audible), titles\n");
}

static void test_pick(void)
{
    struct vk_cand c[6] = { 0 };
    CHECK(volkeys_pick(c, 6) == -1, "nothing playing: the master");
    c[0] = (struct vk_cand){ 0, 1, 9 };                  // a game playing: not a target
    CHECK(volkeys_pick(c, 6) == -1, "a game playing: still the master");
    c[4] = (struct vk_cand){ 1, 1, 3 };                  // DLNA in the background
    CHECK(volkeys_pick(c, 6) == 4, "a background app playing");
    c[3] = (struct vk_cand){ 1, 0, 7 };                  // a microapp that stopped
    CHECK(volkeys_pick(c, 6) == 4, "one that stopped is not");
    c[5] = (struct vk_cand){ 1, 1, 5 };                  // started later
    CHECK(volkeys_pick(c, 6) == 5, "several: the one that started last");
    c[4].since = 11;
    CHECK(volkeys_pick(c, 6) == 4, "...whichever that is");
    printf("  target: master unless a non-game program plays; the newest player wins\n");
}

static void test_settings(void)
{
    struct os_settings s, r;
    char js[1024];
    os_settings_defaults(&s, 0);
    CHECK(s.volume == 100, "default 100");
    for (int v = 0; v <= 100; v += 5) {
        s.volume = v;
        s.media_volume = 65536 - v * 613;
        int n = os_settings_format(&s, js, sizeof js);
        os_settings_defaults(&r, 0);
        CHECK(n > 0 && os_settings_parse(js, (size_t)n, &r) == 0 && r.volume == v && s.media_volume == r.media_volume, "round trip %d", v);
    }
    const char *bad = "{\"audio\":{\"volume\":150}}", *neg = "{\"audio\":{\"volume\":-1}}", *str = "{\"audio\":{\"volume\":\"loud\"}}";
    os_settings_defaults(&r, 0);
    CHECK(os_settings_parse(bad, strlen(bad), &r) == 0 && r.volume == 100, "out of range: kept");
    CHECK(os_settings_parse(neg, strlen(neg), &r) == 0 && r.volume == 100, "negative: kept");
    CHECK(os_settings_parse(str, strlen(str), &r) == 0 && r.volume == 100, "not a number: kept");
    const char *old = "{\"version\":1,\"performance_overlay\":{\"level\":\"fps\",\"corner\":\"top-left\"}}";
    CHECK(os_settings_parse(old, strlen(old), &r) == 0 && r.volume == 100 && r.media_volume == 65536, "a file from before: 100");

    // live: a volume chosen before the file is read does not cost the file's other settings
    CHECK(os_settings_volume() == 100 && !os_settings_stored(), "boot: 100, nothing stored");
    os_settings_set_volume(40);
    CHECK(os_settings_volume() == 40 && !os_settings_stored(), "chosen before the file: not yet a stored choice");
    os_settings_defaults(&r, 0);
    CHECK(os_settings_parse(old, strlen(old), &r) == 0, "the file");
    r.volume = 70;
    CHECK(os_settings_adopt_loaded(&r) == 1, "the file is taken");
    os_settings_load_done();
    struct os_settings g;
    os_settings_get(&g);
    CHECK(g.perf_level == PERF_LEVEL_FPS && g.perf_corner == PERF_CORNER_TOP_LEFT && g.volume == 40,
          "the file's settings, the volume chosen (%d %d %d)", g.perf_level, g.perf_corner, g.volume);
    uint32_t gen = os_settings_generation();
    os_settings_set_volume(140);
    CHECK(os_settings_volume() == 100 && os_settings_generation() != gen, "clamped, and a change to save");
    gen = os_settings_generation();
    os_settings_set_volume(100);
    CHECK(os_settings_generation() == gen, "the same again: nothing to save");
    printf("  settings: audio.volume round trip, bad values kept out, an early choice keeps the file's other settings\n");
}

static void test_now_playing(void)
{
    char o[96];
    volkeys_np_line(o, sizeof o, "Daft Punk", "One More Time");
    CHECK(!strcmp(o, "Daft Punk - One More Time"), "artist - title (%s)", o);
    volkeys_np_line(o, sizeof o, "", "Untitled Stream");
    CHECK(!strcmp(o, "Untitled Stream"), "title alone (%s)", o);
    volkeys_np_line(o, sizeof o, "Somebody", "");
    CHECK(!strcmp(o, "Somebody"), "artist alone (%s)", o);
    volkeys_np_line(o, sizeof o, "", "");
    CHECK(!o[0], "nothing: empty");
    volkeys_np_line(o, sizeof o, 0, 0);
    CHECK(!o[0], "NULLs: empty");
    volkeys_np_line(o, sizeof o, "The Quite Extraordinarily Long Named Orchestra of Somewhere", "Song");
    CHECK(!strcmp(o, "The Quite Extraordinarily... - Song"), "a long artist is cut so the title shows (%s)", o);
    CHECK(strlen(o) <= VK_NP_ARTIST + 3 + 4, "cut length (%zu)", strlen(o));
    volkeys_np_line(o, sizeof o, "Bj\xC3\xB6rk", "J\xC3\xB3ga \xE2\x80\x94 Live \xE2\x80\x9C" "demo\xE2\x80\x9D \xE6\x97\xA5");
    CHECK(!strcmp(o, "Bjork - Joga - Live \"demo\" ?"), "folded to the panel fonts (%s)", o);
    char small[8];
    volkeys_np_line(small, sizeof small, "Artist", "Title");
    CHECK(!strcmp(small, "Artist "), "bounded by the buffer (%s)", small);
    printf("  now playing line: artist - title, either alone, long artist cut, UTF-8 folded, bounded\n");
}

static void test_media_keys(void)
{
    CHECK(volkeys_kbd_media(0xE8) == MK_PLAY_PAUSE && volkeys_kbd_media(0xE9) == MK_STOP &&
          volkeys_kbd_media(0xEA) == MK_PREV && volkeys_kbd_media(0xEB) == MK_NEXT, "boot keyboard media usages");
    CHECK(volkeys_kbd_media(0xE7) < 0 && volkeys_kbd_media(0xEC) < 0 && volkeys_kbd_media(0x80) < 0, "others are not");
    CHECK(volkeys_media_cmd(MK_PLAY_PAUSE) == PIN_MEDIA_CMD_TOGGLE && volkeys_media_cmd(MK_STOP) == PIN_MEDIA_CMD_STOP &&
          volkeys_media_cmd(MK_PREV) == PIN_MEDIA_CMD_PREV && volkeys_media_cmd(MK_NEXT) == PIN_MEDIA_CMD_NEXT, "commands");
    CHECK(volkeys_media_cmd(-1) == 0 && volkeys_media_cmd(MK_N) == 0, "out of range: none");
    printf("  transport keys: keyboard page 0xE8..0xEB and their media commands\n");
}

int main(void)
{
    test_keys();
    test_now_playing();
    test_media_keys();
    test_levels();
    test_pick();
    test_settings();
    printf(fails ? "volkeys host: %d FAILED\n" : "volkeys host: all pass\n", fails);
    return fails != 0;
}
