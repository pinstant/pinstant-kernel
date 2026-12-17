// test_guest.c - host test for src/kernel/guest.c (pure part). GPL-2.0-or-later.
#include <stdio.h>
#include <string.h>
#include "guest.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void t_presentation(void)
{
    CHECK(guest_presentation(3, "modal") == GUEST_MODAL);
    CHECK(guest_presentation(3, "Modal") == GUEST_MODAL);
    CHECK(guest_presentation(3, "micro") == GUEST_MICRO);
    CHECK(guest_presentation(3, "") == GUEST_FULL);
    CHECK(guest_presentation(3, "full") == GUEST_FULL);
    CHECK(guest_presentation(3, "window") == GUEST_FULL);
    CHECK(guest_presentation(0, "modal") == GUEST_FULL);    // games are never modal
    CHECK(guest_presentation(1, "micro") == GUEST_FULL);
    CHECK(guest_presentation(3, 0) == GUEST_FULL);
}

static void t_theme(void)
{
    struct guest_theme t;
    CHECK(sizeof t == 128);
    guest_theme_from_json(0, 0, &t);
    CHECK(t.size == 128 && t.mode == GUEST_THEME_DARK);
    CHECK(t.color[GTC_ACCENT] == 0xFFA32258u);
    CHECK(t.color[GTC_BG] == 0xFF17141Cu);
    CHECK(t.color[GTC_ON_ACCENT] == 0xFFFFFFFFu);
    CHECK((t.color[GTC_SCRIM] >> 24) == 0x99);
    CHECK(t.text_scale == 100 && !strcmp(t.font, "Plus Jakarta Sans"));
    for (int i = 0; i < GTC_COUNT; i++) if (i != GTC_SCRIM) CHECK((t.color[i] >> 24) == 0xFF);

    const char *js = "{\"mode\":\"light\",\"accent\":\"#2E86DE\",\"text_scale\":125,\"reduce_motion\":true,"
                     "\"background\":{\"kind\":\"image\",\"path\":\"1:/system/bg.jpg\"}}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.mode == GUEST_THEME_LIGHT);
    CHECK(t.color[GTC_ACCENT] == 0xFF2E86DEu);
    CHECK(t.color[GTC_BG] == 0xFFF7F5F9u);
    CHECK(t.text_scale == 125);
    CHECK(t.flags & GUEST_THEME_REDUCE_MOTION);

    // a pale accent on a light theme is darkened; a pale accent gets dark text on it
    js = "{\"mode\":\"light\",\"accent\":\"#F2E94E\"}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.color[GTC_ACCENT] != 0xFFF2E94Eu);
    js = "{\"mode\":\"dark\",\"accent\":\"#F2E94E\"}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.color[GTC_ACCENT] == 0xFFF2E94Eu && t.color[GTC_ON_ACCENT] == 0xFF0D0B10u);

    // junk keeps the defaults
    js = "{\"mode\":7,\"accent\":\"#12\",\"text_scale\":5000}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.mode == GUEST_THEME_DARK && t.color[GTC_ACCENT] == 0xFFA32258u && t.text_scale == 100);
    guest_theme_from_json("not json", 8, &t);
    CHECK(t.mode == GUEST_THEME_DARK);

    // Glass (7.2): the dashboard's default is on, its most blur (30 on its blur scale); "off" or 0 = no blur
    guest_theme_from_json(0, 0, &t);
    CHECK((t.flags & GUEST_THEME_GLASS) && t.glass_blur == 30 && t.glass_dim == 75);
    js = "{\"glass\": \"off\", \"glass_blur\": 60}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(!(t.flags & GUEST_THEME_GLASS) && t.glass_blur == 0);
    js = "{\"glass\": \"blur\", \"glass_blur\": 27, \"glass_dim\": 90}";    // the blur scale: kept
    guest_theme_from_json(js, strlen(js), &t);
    CHECK((t.flags & GUEST_THEME_GLASS) && t.glass_blur == 27 && t.glass_dim == 90);
    js = "{\"glass_blur\": 20, \"glass_dim\": 12}";                             // old scale: 20 % -> 70 % -> 21; dim clamped
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.glass_blur == 21 && t.glass_dim == 50);
    js = "{\"glass\": \"simple\"}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK((t.flags & GUEST_THEME_GLASS) && t.glass_blur == 0);
    js = "{\"glass\": \"blur\"}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK((t.flags & GUEST_THEME_GLASS) && t.glass_blur == 30);
    js = "{\"glass_blur\": 500}";
    guest_theme_from_json(js, strlen(js), &t);
    CHECK(t.glass_blur == 30);
}

static void t_place(void)
{
    int x, y;
    CHECK(guest_place(1920, 1080, 720, 600, 0, 0, 0, 0, &x, &y) == 0 && x == 600 && y == 240);
    CHECK(guest_place(1920, 1080, 721, 601, 0, 0, 0, 0, &x, &y) == 0 && (x & 1) == 0 && y == 239);
    CHECK(guest_place(1920, 1080, 400, 300, 1700, -20, 400, 300, &x, &y) == 0 && x == 1520 && y == 0);
    CHECK(guest_place(1920, 1080, 2000, 300, 0, 0, 0, 0, &x, &y) == -1);
    CHECK(guest_place(1920, 1080, 0, 300, 0, 0, 0, 0, &x, &y) == -1);
}

static void t_badges(void)
{
    struct guest_badge tab[GUEST_BADGES];
    memset(tab, 0, sizeof tab);
    CHECK(guest_badge_put(tab, GUEST_BADGES, "org.pinstant.micro.chat", 3, 0) == 0);
    const struct guest_badge *b = guest_badge_find(tab, GUEST_BADGES, "org.pinstant.micro.chat");
    CHECK(b && b->count == 3 && b->text[0] == 0);
    CHECK(guest_badge_put(tab, GUEST_BADGES, "org.pinstant.micro.chat", 0, "Sam: gg") == 0);
    b = guest_badge_find(tab, GUEST_BADGES, "org.pinstant.micro.chat");
    CHECK(b && b->count == 0 && !strcmp(b->text, "Sam: gg"));
    CHECK(guest_badge_put(tab, GUEST_BADGES, "org.pinstant.micro.chat", 0, "") == 0);
    CHECK(!guest_badge_find(tab, GUEST_BADGES, "org.pinstant.micro.chat"));
    char id[32];
    for (int i = 0; i < GUEST_BADGES; i++) { snprintf(id, sizeof id, "a.%d", i); CHECK(guest_badge_put(tab, GUEST_BADGES, id, 1, 0) == 0); }
    CHECK(guest_badge_put(tab, GUEST_BADGES, "one.too.many", 1, 0) == -1);
    CHECK(guest_badge_put(tab, GUEST_BADGES, "a.3", 9, 0) == 0);              // update in place still works
    CHECK(guest_badge_find(tab, GUEST_BADGES, "a.3")->count == 9);
    CHECK(guest_badge_put(tab, GUEST_BADGES, "", 1, 0) == -1);
}

int main(void)
{
    t_presentation();
    t_theme();
    t_place();
    t_badges();
    printf(fails ? "guest: %d FAILED\n" : "guest: all passed\n", fails);
    return fails != 0;
}
