// media_test.c - host test of the OS media session (src/kernel/media.c).
// bash test/media/run.sh. Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "media.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static struct pin_media_info info(uint32_t state, const char *title)
{
    struct pin_media_info i;
    memset(&i, 0, sizeof i);
    i.size = sizeof i;
    i.state = state;
    i.caps = PIN_MEDIA_CAN_PAUSE | PIN_MEDIA_CAN_NEXT;
    snprintf(i.title, sizeof i.title, "%s", title);
    snprintf(i.artist, sizeof i.artist, "Artist");
    i.duration_ms = 200000;
    i.volume = -1;
    return i;
}

static struct pin_media_status st(void)
{
    struct pin_media_status s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    return s;
}

static int A, B, C;    // owners (programs)

static void test_next(void)
{
    media_reset();
    struct pin_media_info i = info(PIN_MEDIA_PLAYING, "One");
    struct pin_media_status s = st();
    struct pin_media_cmd cmd;
    i.queue_pos = i.queue_len = 1;
    CHECK(!media_update(&A, "player", &i, 0));
    CHECK(!media_get(0, &s, 0) && !(s.caps & PIN_MEDIA_CAN_NEXT));
    CHECK(media_send(0, 1, PIN_MEDIA_SRC_KEY, PIN_MEDIA_CMD_NEXT, 0, 0, 0) == PIN_E_NOENT);
    CHECK(!media_take("player", &cmd, 0, 0));
    i.queue_len = 2;
    CHECK(!media_update(&A, "player", &i, 0));
    CHECK(!media_get(0, &s, 0) && (s.caps & PIN_MEDIA_CAN_NEXT));
    i.queue_pos = 2;
    CHECK(!media_update(&A, "player", &i, 0));
    CHECK(!media_get("player", &s, 0) && !(s.caps & PIN_MEDIA_CAN_NEXT));
    i.queue_pos = i.queue_len = 0;
    CHECK(!media_update(&A, "player", &i, 0));
    CHECK(!media_get(0, &s, 0) && (s.caps & PIN_MEDIA_CAN_NEXT));
    i.caps &= ~PIN_MEDIA_CAN_NEXT;
    CHECK(!media_update(&A, "player", &i, 0));
    CHECK(!media_get(0, &s, 0) && !(s.caps & PIN_MEDIA_CAN_NEXT));
}

static void test_basic(void)
{
    media_reset();
    struct pin_media_status s = st();
    CHECK(media_get(0, &s, 0) == PIN_E_NOENT);
    CHECK(media_serial() == 0 && media_active_app() == 0);
    struct pin_media_info i = info(PIN_MEDIA_PLAYING, "Song one");
    i.position_ms = 1000;
    CHECK(media_update(&A, "org.x.music", &i, 5000000) == 0);
    uint32_t ser = media_serial();
    CHECK(ser != 0);
    CHECK(media_get(0, &s, 7000000) == 0);
    CHECK(!media_app_buffering("org.x.music"));
    CHECK(!strcmp(s.app_id, "org.x.music") && !strcmp(s.title, "Song one") && s.state == PIN_MEDIA_PLAYING);
    CHECK(s.position_ms == 3000);                                  // advanced 2 s while playing
    CHECK(media_get(0, &s, 900000000) == 0 && s.position_ms == 200000);   // clamped to the duration
    i.state = PIN_MEDIA_PAUSED;
    i.position_ms = 4000;
    CHECK(media_update(&A, "org.x.music", &i, 8000000) == 0);
    CHECK(media_serial() != ser);
    CHECK(media_get(0, &s, 99000000) == 0 && s.position_ms == 4000);    // paused: no advance
    // bad input
    struct pin_media_info bad = i;
    bad.size = 8;
    CHECK(media_update(&A, "org.x.music", &bad, 0) == PIN_E_INVAL);
    bad = i;
    bad.state = 9;
    CHECK(media_update(&A, "org.x.music", &bad, 0) == PIN_E_INVAL);
    bad = i;
    uint32_t px = 0;
    bad.art = &px;
    bad.art_w = 129;
    bad.art_h = 1;
    CHECK(media_update(&A, "org.x.music", &bad, 0) == PIN_E_INVAL);
    // STOPPED ends it
    i.state = PIN_MEDIA_STOPPED;
    CHECK(media_update(&A, "org.x.music", &i, 0) == 0);
    CHECK(media_get(0, &s, 0) == PIN_E_NOENT && media_serial() == 0);
    CHECK(media_end(&A) == PIN_E_NOENT);
}

static void test_art_and_text(void)
{
    media_reset();
    static uint32_t art[64 * 64], back[128 * 128];
    for (int k = 0; k < 64 * 64; k++) art[k] = 0xFF000000u | (uint32_t)k;
    struct pin_media_info i = info(PIN_MEDIA_PLAYING, "x");
    // a title that fills the field and ends inside a 3-byte UTF-8 character
    memset(i.title, 'a', sizeof i.title);
    i.title[125] = (char)0xE2; i.title[126] = (char)0x82; i.title[127] = (char)0xAC;   // no NUL at all
    i.art = art; i.art_w = 64; i.art_h = 64;
    CHECK(media_update(&A, "app.a", &i, 0) == 0);
    memset(art, 0, sizeof art);                                     // it was copied
    struct pin_media_status s = st();
    s.art_out = back;
    s.art_cap = 128 * 128;
    CHECK(media_get(0, &s, 0) == 0);
    CHECK(strlen(s.title) == 125);                                  // cut before the partial character
    CHECK(s.art_w == 64 && s.art_h == 64 && back[0] == 0xFF000000u && back[4095] == (0xFF000000u | 4095));
    uint32_t as = s.art_serial;
    i.art = 0;                                                      // keep it
    i.title[0] = 0;
    CHECK(media_update(&A, "app.a", &i, 0) == 0);
    s = st();
    CHECK(media_get(0, &s, 0) == 0 && s.art_serial == as && s.art_w == 64);
    i.flags = PIN_MEDIA_F_ART_CLEAR;
    CHECK(media_update(&A, "app.a", &i, 0) == 0);
    s = st();
    CHECK(media_get(0, &s, 0) == 0 && s.art_serial != as && s.art_w == 0);
    // art_out too small: sizes still reported, nothing copied
    i.flags = 0; i.art = art; i.art_w = 64; i.art_h = 64;
    CHECK(media_update(&A, "app.a", &i, 0) == 0);
    back[0] = 7;
    s = st(); s.art_out = back; s.art_cap = 100;
    CHECK(media_get(0, &s, 0) == 0 && s.art_w == 64 && back[0] == 7);
}

static void test_active_and_pause_others(void)
{
    media_reset();
    struct pin_media_info a = info(PIN_MEDIA_PLAYING, "A song"), b = info(PIN_MEDIA_PAUSED, "B pod");
    CHECK(media_update(&A, "app.a", &a, 0) == 0);
    CHECK(media_update(&B, "app.b", &b, 0) == 0);
    CHECK(!strcmp(media_active_app(), "app.a"));                    // the playing one wins over the newer paused one
    struct pin_media_cmd c;
    CHECK(media_take("app.a", &c, 0, 0) == 0);
    b.state = PIN_MEDIA_PLAYING;
    CHECK(media_update(&B, "app.b", &b, 0) == 0);                    // B starts: A is told to pause
    CHECK(!strcmp(media_active_app(), "app.b"));
    CHECK(media_take("app.a", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_PAUSE && c.source == PIN_MEDIA_SRC_OS);
    CHECK(media_take("app.b", &c, 0, 0) == 0);
    a.state = PIN_MEDIA_PAUSED;
    CHECK(media_update(&A, "app.a", &a, 0) == 0);
    CHECK(!strcmp(media_active_app(), "app.b"));                    // still the playing one
    b.state = PIN_MEDIA_PAUSED;
    CHECK(media_update(&B, "app.b", &b, 0) == 0);
    a.position_ms = 1;
    CHECK(media_update(&A, "app.a", &a, 0) == 0);
    CHECK(!strcmp(media_active_app(), "app.a"));                    // none playing: the newest
    // the owner exits: its session goes
    media_owner_gone(&A);
    CHECK(!strcmp(media_active_app(), "app.b"));
    media_owner_gone(&B);
    CHECK(media_active_app() == 0);
    // sessions are limited
    struct pin_media_info x = info(PIN_MEDIA_PAUSED, "x");
    static int o[MEDIA_SESSIONS + 1];
    for (int k = 0; k < MEDIA_SESSIONS; k++) CHECK(media_update(&o[k], "app.many", &x, 0) == 0);
    CHECK(media_update(&o[MEDIA_SESSIONS], "app.many", &x, 0) == PIN_E_NOMEM);
}

static void test_commands(void)
{
    media_reset();
    struct pin_media_cmd c;
    char buf[2048];
    // no session, no inbox: nowhere to go
    CHECK(media_send(0, 1, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_PAUSE, 0, 0, 0) == PIN_E_NOENT);
    CHECK(media_send("app.a", 0, PIN_MEDIA_SRC_APP, PIN_MEDIA_CMD_CUSTOM, 0, "q", 1) == PIN_E_NOENT);
    // the background instance polls once: now its UI can hand it a queue before anything plays
    CHECK(media_take("app.a", &c, buf, sizeof buf) == 0);
    memset(buf, 'Q', 1024);
    CHECK(media_send("app.a", 0, 9, PIN_MEDIA_CMD_CUSTOM, 42, buf, 1024) == 0);
    CHECK(media_send("app.a", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, buf, 1025) == PIN_E_INVAL);
    memset(buf, 0, sizeof buf);
    CHECK(media_take("app.a", &c, buf, 16) == 1 && c.cmd == PIN_MEDIA_CMD_CUSTOM && c.arg == 42 && c.len == 1024 &&
          c.source == PIN_MEDIA_SRC_APP && buf[15] == 'Q' && buf[16] == 0);
    // standard commands need a session
    struct pin_media_info a = info(PIN_MEDIA_PLAYING, "A");
    CHECK(media_update(&A, "app.a", &a, 0) == 0);
    CHECK(media_send("app.other", 0, PIN_MEDIA_SRC_APP, PIN_MEDIA_CMD_PAUSE, 0, 0, 0) == PIN_E_ACCES);   // a game
    CHECK(media_send("org.shell", 1, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_NEXT, 0, 0, 0) == 0);              // a shell
    CHECK(media_send(0, 1, PIN_MEDIA_SRC_KEY, PIN_MEDIA_CMD_TOGGLE, 0, 0, 0) == 0);                    // a key
    CHECK(media_send("app.a", 0, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_SEEK, 1000, 0, 0) == 0);              // its own UI
    CHECK(media_send("app.a", 0, PIN_MEDIA_SRC_OS, PIN_MEDIA_CMD_SEEK, 5000, 0, 0) == 0);              // replaces
    CHECK(media_send(0, 1, 0, 99, 0, 0, 0) == PIN_E_INVAL);
    CHECK(media_send(0, 1, 0, PIN_MEDIA_CMD_PLAY, 0, buf, 4) == PIN_E_INVAL);                        // data: CUSTOM only
    CHECK(media_waiting("app.a") == 3);
    CHECK(media_take("app.a", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_NEXT && c.source == PIN_MEDIA_SRC_OS);
    CHECK(media_take("app.a", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_TOGGLE && c.source == PIN_MEDIA_SRC_KEY);
    CHECK(media_take("app.a", &c, 0, 0) == 1 && c.cmd == PIN_MEDIA_CMD_SEEK && c.arg == 5000 && c.source == PIN_MEDIA_SRC_APP);
    CHECK(media_take("app.a", &c, 0, 0) == 0);
    // a full inbox says so; nothing is lost silently
    int got = 0;
    for (int k = 0; k < MEDIA_QUEUE + 3; k++) got += media_send(0, 1, 0, PIN_MEDIA_CMD_NEXT, 0, 0, 0) == 0;
    CHECK(got == MEDIA_QUEUE);
    CHECK(media_send(0, 1, 0, PIN_MEDIA_CMD_NEXT, 0, 0, 0) == PIN_E_AGAIN);
    int n = 0;
    while (media_take("app.a", &c, 0, 0) == 1) n++;
    CHECK(n == MEDIA_QUEUE);
    // inboxes are limited but reused: apps without a session make room
    media_reset();
    for (int k = 0; k < MEDIA_INBOXES + 2; k++) {
        char id[16];
        snprintf(id, sizeof id, "app.%d", k);
        CHECK(media_take(id, &c, 0, 0) == 0);
    }
    CHECK(media_send("app.5", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "x", 1) == 0);
    CHECK(media_send("app.0", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "x", 1) == PIN_E_NOENT);   // evicted (oldest)
    (void)C;
}

static void test_volume_steps(void)
{
    media_reset();
    CHECK(media_step_volume(-4096) == PIN_E_NOENT);
    CHECK(!media_app_buffering("app.volume"));
    struct pin_media_info a = info(PIN_MEDIA_PLAYING, "volume");
    a.volume = 2000;   // stale client values never change the mixer
    CHECK(media_update(&A, "app.volume", &a, 0) == 0);
    media_set_level(32768, 0);
    CHECK(media_step_volume(-4096) == 0 && media_step_volume(-4096) == 0);
    CHECK(media_update(&A, "app.volume", &a, 1) == 0);
    CHECK(media_volume() == 24576 && media_waiting("app.volume") == 0);
    CHECK(media_send("app.other", 0, PIN_MEDIA_SRC_APP, PIN_MEDIA_CMD_VOLUME, 0, 0, 0) == PIN_E_ACCES);
    CHECK(media_send("app.volume", 0, PIN_MEDIA_SRC_APP, PIN_MEDIA_CMD_VOLUME, 32768, 0, 0) == 0);
    CHECK(media_volume() == 32768 && !media_waiting("app.volume"));
    media_set_level(32768, 1);
    CHECK(media_is_muted() && media_volume() == 0);
    CHECK(media_step_volume(4096) == 0 && media_volume() == 36864 && !media_is_muted());
    CHECK(media_step_volume(-100000) == 0 && media_volume() == 0);
    CHECK(media_step_volume(100000) == 0 && media_volume() == 65536);
    media_set_level(49152, 0);
    media_owner_gone(&A);
    a.volume = 8192;
    CHECK(media_update(&B, "app.new", &a, 3) == 0);
    struct pin_media_status st = {.size=sizeof st};
    CHECK(media_get(0, &st, 3) == 0 && st.volume == 49152 && (st.caps & PIN_MEDIA_CAN_VOLUME));
    CHECK(!media_waiting("app.new"));
    a.state = PIN_MEDIA_BUFFERING;
    CHECK(media_update(&B, "app.new", &a, 4) == 0);
    CHECK(media_app_buffering("app.new") && !media_app_buffering("other.app"));
    a.state = PIN_MEDIA_PAUSED;
    CHECK(media_update(&B, "app.new", &a, 5) == 0);
    CHECK(!media_app_buffering("app.new"));
}

static void test_resident_lifetime(void)
{
    media_reset();
    struct pin_media_cmd c;
    CHECK(media_send("player", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "q", 1) == PIN_E_NOENT);
    CHECK(media_resident_register(0, "player") == PIN_E_INVAL);
    CHECK(media_resident_register(&A, "") == PIN_E_INVAL);
    CHECK(media_resident_register(&A, "player") == 0);
    CHECK(media_resident_register(&A, "player") == 0);
    CHECK(media_resident_register(&B, "player") == PIN_E_BUSY);
    for (int k = 0; k < MEDIA_INBOXES * 4; k++) {
        char app[32]; snprintf(app, sizeof app, "transient.%d", k);
        CHECK(media_take(app, &c, 0, 0) == 0);
    }
    CHECK(media_send("player", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "q", 1) == 0);
    media_owner_gone(&B); // the UI/another owner cannot unregister the resident
    char data[8] = {0};
    CHECK(media_take("player", &c, data, sizeof data) == 1 && data[0] == 'q');
    CHECK(media_send("player", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "old", 3) == 0);
    media_owner_gone(&A);
    CHECK(media_send("player", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "q", 1) == PIN_E_NOENT);
    CHECK(media_resident_register(&B, "player") == 0);
    CHECK(media_take("player", &c, data, sizeof data) == 0); // no stale predecessor queue
    media_reset();
    // All pinned inboxes: bounded failure, never silently evict a resident.
    int owners[MEDIA_INBOXES + 1];
    for (int k = 0; k < MEDIA_INBOXES; k++) {
        char app[32]; snprintf(app, sizeof app, "resident.%d", k);
        CHECK(media_resident_register(&owners[k], app) == 0);
    }
    CHECK(media_resident_register(&owners[MEDIA_INBOXES], "extra") == PIN_E_NOMEM);
    CHECK(media_take("extra", &c, 0, 0) == PIN_E_NOMEM);
    media_owner_gone(&owners[0]);
    CHECK(media_resident_register(&owners[MEDIA_INBOXES], "extra") == 0);
    // Non-resident queued messages are not LRU casualties either.
    media_reset();
    CHECK(media_take("delayed", &c, 0, 0) == 0);
    CHECK(media_send("delayed", 0, 0, PIN_MEDIA_CMD_CUSTOM, 0, "x", 1) == 0);
    for (int k = 0; k < MEDIA_INBOXES * 4; k++) {
        char app[32]; snprintf(app, sizeof app, "reader.%d", k);
        CHECK(media_take(app, &c, 0, 0) == 0);
    }
    CHECK(media_take("delayed", &c, data, sizeof data) == 1 && data[0] == 'x');
}

int main(void)
{
    test_basic();
    test_art_and_text();
    test_active_and_pause_others();
    test_commands();
    test_next();
    test_volume_steps();
    test_resident_lifetime();
    media_reset();
    printf(fails ? "media_test: %d FAILED\n" : "media_test: all passed\n", fails);
    return fails != 0;
}
