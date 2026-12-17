// test_glass_window.c - sg_build_window (docs/modal-apps.md "Window glass") on the host.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "sysui_glass.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

enum { SW = 1920, SH = 1080 };
static uint32_t screen[SW * SH];
static uint32_t win[1920 * 1080];

static int lum(uint32_t c) { return ((c >> 16 & 255) + (c >> 8 & 255) + (c & 255)) / 3; }

static void test_screen(void)   // a dashboard-ish frame: gradient, a bright bar, coloured cards
{
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++) {
            uint32_t r = 13 + y / 60, g = 11 + y / 90, b = 16 + y / 40;
            if (y > 380 && y < 700 && x > 96 && (x - 96) % 420 < 380) { r = 120 + (x / 7) % 80; g = 60; b = 140 + (y / 5) % 60; }
            if (y > 140 && y < 200 && x > 96 && x < 1200) r = g = b = 220;
            screen[y * SW + x] = r << 16 | g << 8 | b;
        }
}

static void shot(const char *dir, const char *name, int x, int y, int w, int h)
{
    char p[512];
    snprintf(p, sizeof p, "%s/glass_window_%s.ppm", dir, name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SW, SH);
    for (int j = 0; j < SH; j++)
        for (int i = 0; i < SW; i++) {
            uint32_t s = screen[j * SW + i];
            int r = (int)(s >> 16 & 255) * 40 / 100, g = (int)(s >> 8 & 255) * 40 / 100, b = (int)(s & 255) * 40 / 100;   // the modal scrim
            if (i >= x && i < x + w && j >= y && j < y + h) {
                uint32_t q = win[(j - y) * w + (i - x)], a = q >> 24;
                r = (int)(((q >> 16 & 255) * a + (uint32_t)r * (255 - a)) / 255);
                g = (int)(((q >> 8 & 255) * a + (uint32_t)g * (255 - a)) / 255);
                b = (int)(((q & 255) * a + (uint32_t)b * (255 - a)) / 255);
            }
            unsigned char px[3] = { (unsigned char)r, (unsigned char)g, (unsigned char)b };
            fwrite(px, 1, 3, f);
        }
    fclose(f);
    printf("  wrote %s\n", p);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    test_screen();
    struct sg_plane pl = { screen, SW, SH, SW * 4, 0, 0, SW, SH, 0xFFF, 0 };
    const uint32_t tint = 0x17141C;
    int x = 581, y = 261, w = 760, h = 560, r = 24;     // odd place: not on the 8 px grid

    // keep: 75 = the mini-dash's look before Glass dim; more dim, less of the frame; light ignores it
    CHECK(sg_keep(0, 75) == SG_KEEP_DARK && sg_keep(0, 0) == SG_KEEP_DARK);
    CHECK(sg_keep(0, 100) < SG_KEEP_DARK && sg_keep(0, 50) > SG_KEEP_DARK);
    CHECK(sg_keep(1, 100) == SG_KEEP_LIGHT);

    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, tint, 0, 75, win, w) == 0);
    // the corners: clear outside the rounded rectangle, solid inside and along the edges' middles
    CHECK((win[0] >> 24) == 0 && (win[w - 1] >> 24) == 0 && (win[(h - 1) * w] >> 24) == 0 && (win[h * w - 1] >> 24) == 0);
    CHECK((win[(h / 2) * w] >> 24) == 255 && (win[w / 2] >> 24) == 255 && (win[(h / 2) * w + w / 2] >> 24) == 255);
    CHECK((win[r * w + r] >> 24) == 255);
    int partial = 0;
    for (int i = 0; i < r; i++) { unsigned a = win[2 * w + i] >> 24; if (a > 0 && a < 255) partial = 1; }
    CHECK(partial);                                  // anti-aliased like pui_rrect
    // what is behind shows: the bright bar (y 140..200) is above; the cards (y 380..700) are behind
    int card = lum(win[(500 - y) * w + (700 - x)]);
    int plain = lum(win[(330 - y) * w + (900 - x)]);   // between the bar and the cards: the dark gradient
    CHECK(card > plain + 20);
    shot(dir, "dark", x, y, w, h);

    // Glass dim: 100 darker than 75 darker than 50, same blur
    static uint32_t w50[760 * 560], w100[760 * 560];
    memcpy(w50, win, sizeof w50);
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, tint, 0, 50, w50, w) == 0);
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, tint, 0, 100, w100, w) == 0);
    int p = (500 - y) * w + (700 - x);
    CHECK(lum(w50[p]) > lum(win[p]) && lum(win[p]) > lum(w100[p]));

    // Glass blur: 0 keeps the cards' edge sharp, 30 softens it
    static uint32_t w0[760 * 560];
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 0, tint, 0, 75, w0, w) == 0);
    int e0 = abs(lum(w0[(380 - 12 - y) * w + (700 - x)]) - lum(w0[(380 + 12 - y) * w + (700 - x)]));
    int e1 = abs(lum(win[(380 - 12 - y) * w + (700 - x)]) - lum(win[(380 + 12 - y) * w + (700 - x)]));
    CHECK(e0 > e1);

    // screen-exact: a uniform screen gives a uniform window (no seams at the 8 px grid), the tint formula
    for (int i = 0; i < SW * SH; i++) screen[i] = 0x808080;
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, tint, 0, 75, win, w) == 0);
    uint32_t c = win[(h / 2) * w + w / 2] & 0xFFFFFF;
    int same = 1;
    for (int j = r; j < h - r; j += 7) for (int i = 0; i < w; i += 5) if ((win[j * w + i] & 0xFFFFFF) != (win[j * w + w / 2] & 0xFFFFFF)) same = 0;
    CHECK(same);                                     // rows may differ (the top lift), columns don't
    CHECK((c >> 16 & 255) <= (0x80 * SG_KEEP_DARK + 0x17 * (256 - SG_KEEP_DARK)) / 256 + 10);

    // light theme, and the plain fallback keeps the corners
    test_screen();
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, 0xF7F5F9, 1, 75, win, w) == 0);
    CHECK(lum(win[(h / 2) * w + w / 2]) > 150);
    shot(dir, "light", x, y, w, h);
    sg_fill_window(w, h, r, 0xFF17141Cu, win, w);
    CHECK((win[0] >> 24) == 0 && win[(h / 2) * w + w / 2] == 0xFF17141Cu);
    // nothing behind (no planes): black, tinted
    CHECK(sg_build_window(&pl, 0, SW, SH, x, y, w, h, r, 30, tint, 0, 75, win, w) == 0);
    CHECK((win[(h / 2) * w + w / 2] >> 24) == 255);
    // bad sizes
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, 4, h, r, 30, tint, 0, 75, win, w) == -1);
    CHECK(sg_build_window(&pl, 1, SW, SH, x, y, w, h, r, 30, tint, 0, 75, 0, w) == -1);
    // a full-screen window
    CHECK(sg_build_window(&pl, 1, SW, SH, 0, 0, SW, SH, r, 30, tint, 0, 75, win, SW) == 0);
    CHECK((win[0] >> 24) == 0 && (win[SH / 2 * SW + SW / 2] >> 24) == 255);

    if (fails) { printf("glass window: %d FAILED\n", fails); return 1; }
    printf("glass window: all passed\n");
    return 0;
}
