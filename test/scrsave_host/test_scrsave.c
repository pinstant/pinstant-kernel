// test_scrsave.c - host test of src/kernel/scrsave.c's pure part. GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "scrsave.h"
#include "pin_abi.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static struct scrsave_cfg parse(const char *s)
{
    struct scrsave_cfg c;
    memset(&c, 0x55, sizeof c);
    scrsave_cfg_parse(s, s ? strlen(s) : 0, &c);
    return c;
}

int main(void)
{
    struct scrsave_cfg c = parse(0);
    CHECK(c.timeout_min == 5 && !c.choice[0], "defaults without a file");
    c = parse("{\"timeout_min\": 0, \"choice\": \"random\"}");
    CHECK(c.timeout_min == 0 && !c.choice[0], "off + random");
    c = parse("{\"timeout_min\": 15, \"choice\": \"org.pinstant.saver.clock\"}");
    CHECK(c.timeout_min == 15 && !strcmp(c.choice, "org.pinstant.saver.clock"), "15 + clock");
    c = parse("{\"timeout_min\": -3, \"choice\": 7}");
    CHECK(c.timeout_min == 5 && !c.choice[0], "bad values keep defaults");
    c = parse("{\"rotation\":[\"a\",\"b\",\"b\",false,\"\"],\"audio_rotation\":[\"b\"]}");
    CHECK(c.rotation[0].configured && c.rotation[0].count == 2 && !strcmp(c.rotation[0].id[1], "b") &&
          c.rotation[1].count == 1 && !strcmp(c.rotation[1].id[0], "b"), "ordered and independently deduplicated");
    c = parse("not json");
    CHECK(c.timeout_min == 5 && !c.choice[0], "garbage keeps defaults");
    c = parse("[1,2]");
    CHECK(c.timeout_min == 5, "array keeps defaults");
    // "When music plays" (music viz): off unless set
    c = parse(0);
    CHECK(!c.music_on && !c.music_choice[0], "music saver off without a file");
    c = parse("{\"timeout_min\": 5}");
    CHECK(!c.music_on, "music saver off by default");
    c = parse("{\"music_choice\": \"off\"}");
    CHECK(!c.music_on && !c.music_choice[0], "music off");
    c = parse("{\"music_choice\": \"random\"}");
    CHECK(c.music_on && !c.music_choice[0], "music random");
    c = parse("{\"choice\": \"org.a\", \"music_choice\": \"org.pinstant.shader.led-spectrum\"}");
    CHECK(c.music_on && !strcmp(c.music_choice, "org.pinstant.shader.led-spectrum") && !strcmp(c.choice, "org.a"), "music id");
    c = parse("{\"music_choice\": 3}");
    CHECK(!c.music_on, "bad music value keeps it off");

    CHECK(scrsave_is_activity(PIN_EV_KEY_DOWN, 0), "key down");
    CHECK(scrsave_is_activity(PIN_EV_KEY_UP, 0), "key up resets idle");
    CHECK(scrsave_is_activity(PIN_EV_PAD_BUTTON, 1), "button press");
    CHECK(!scrsave_is_activity(PIN_EV_PAD_BUTTON, 0), "button release alone is not");
    CHECK(!scrsave_is_activity(PIN_EV_PAD_AXIS, 3000), "stick noise inside the deadzone");
    CHECK(!scrsave_is_activity(PIN_EV_PAD_AXIS, -8000), "deadzone edge");
    CHECK(scrsave_is_activity(PIN_EV_PAD_AXIS, -12000), "stick pushed");
    CHECK(scrsave_is_activity(PIN_EV_PAD_AXIS, 20000), "trigger pulled");
    // mouse (agent F): presses and wheel turns count; releases, empty reports and jitter don't
    CHECK(scrsave_is_activity(PIN_EV_MOUSE_BUTTON, 1), "mouse button press");
    CHECK(!scrsave_is_activity(PIN_EV_MOUSE_BUTTON, 0), "mouse button release alone is not");
    CHECK(scrsave_is_activity(PIN_EV_MOUSE_WHEEL, -1), "wheel turned");
    CHECK(!scrsave_is_activity(PIN_EV_MOUSE_WHEEL, 0), "wheel report with no clicks");
    CHECK(!scrsave_is_activity(PIN_EV_MOUSE_MOVE, 40), "moves go through scrsave_mouse_travel");
    {
        uint32_t acc = 0; uint64_t last = 0, t = 100000;
        int hit = 0;
        for (int i = 0; i < 100; i++) hit |= scrsave_mouse_travel(&acc, &last, t += 16, 0, 0);
        CHECK(!hit, "empty reports (travel 0) never count");
        hit = 0;
        for (int i = 0; i < 60; i++) hit |= scrsave_mouse_travel(&acc, &last, t += 2000, (i & 1) ? 1 : -1, 0);
        CHECK(!hit, "a pixel of jitter every 2 s never counts");
        hit = 0;
        for (int i = 0; i < 5; i++) hit |= scrsave_mouse_travel(&acc, &last, t += 100, 1, 1);
        CHECK(!hit, "10 px within a second is still jitter");
        CHECK(scrsave_mouse_travel(&acc, &last, t += 100, 2, 0), "12 px within a second counts");
        CHECK(scrsave_mouse_travel(&acc, &last, t += 16, 0, -30), "a real move (dy only) counts");
        CHECK(!scrsave_mouse_travel(&acc, &last, t += 5000, 6, 0) && scrsave_mouse_travel(&acc, &last, t += 200, -7, 0),
              "the window restarts after a pause, then adds up");
    }
    CHECK(!scrsave_is_activity(PIN_EV_NET_CHANGED, 1), "net change is not input");
    CHECK(!scrsave_is_activity(PIN_EV_DEVICE_ADDED, 1), "pad plugged in is not input");
    CHECK(!scrsave_is_activity(PIN_EV_RESUMED, 0), "lifecycle is not input");

    CHECK(scrsave_pick(0, -1, 1) == -1, "none installed");
    CHECK(scrsave_pick(1, 0, 99) == 0, "only one: always it");
    int seen[3] = {0};
    for (uint64_t s = 1; s < 3000; s++) {
        int prev = (int)(s % 3), k = scrsave_pick(3, prev, s * 2654435761ULL);
        CHECK(k >= 0 && k < 3 && k != prev, "pick %d prev %d", k, prev);
        if (k >= 0 && k < 3) seen[k]++;
    }
    CHECK(seen[0] > 600 && seen[1] > 600 && seen[2] > 600, "spread %d %d %d", seen[0], seen[1], seen[2]);

    CHECK(scrsave_category_is_saver("screensaver"), "cat");
    CHECK(scrsave_category_is_saver("ScreenSaver"), "cat any case");
    CHECK(!scrsave_category_is_saver("screensavers"), "exact");
    CHECK(!scrsave_category_is_saver("Media"), "media");
    CHECK(scrsave_category_is_saver("Screen savers"), "store name");
    CHECK(scrsave_category_is_saver("screen SAVERS"), "store name any case");
    CHECK(!scrsave_category_is_saver(""), "empty");

    printf(fails ? "scrsave_host: %d FAILED\n" : "scrsave_host: all passed\n", fails);
    return fails != 0;
}
