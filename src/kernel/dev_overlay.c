// dev_overlay.c - the developer-build version tag: while the running OS or
// dashboard is a developer build (sysupdate.c: a kernel deployed from a PC,
// a dashboard with no store record), a small line in the bottom-right corner
// over everything (dashboard, games, apps), e.g.
//   OS 7.0.0-dev.20261212+8dffb4c  |  Dash 32.0.0-dev.11n+d6c49b8
// White at 50 %, no plate. One ARGB plane on HVS overlay slot 10, painted
// once when the text is set; each display-list build only places it (above
// the dashboard's hint bar, in the strip under it, clear of the performance overlay). Store builds
// never show it. GPL-2.0-or-later.
#include "dev_overlay.h"
#include "hvs.h"
#include "sysui_draw.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void dcache_clean_range(const void *, unsigned long);

#define DEV_OV_SLOT   10            // hvs.c OV_DEVVER
#define DEV_W_MAX     760
#define DEV_H         24
#define DEV_MARGIN_X  48            // the performance overlay's safe-area inset
#define DEV_BOTTOM    5             // under the dashboard's footer hint bar (it ends ~30 px from the bottom): over no content row (Settings' last row sat under it at 84)
#define DEV_GAP       12

static uint32_t __attribute__((aligned(64))) pixels[DEV_W_MAX * DEV_H];
static struct { char text[128]; int want, painted, on_screen, w, x, y, fonts; } d;

void dev_overlay_set(const char *text)
{
    if (!text) text = "";
    if (!strcmp(text, d.text) && d.want == (text[0] != 0)) return;
    snprintf(d.text, sizeof d.text, "%s", text);
    __atomic_store_n(&d.painted, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&d.want, text[0] != 0, __ATOMIC_RELEASE);
}

static void paint(void)
{
    if (!d.fonts) { sysui_fonts_init(); d.fonts = 1; }
    const struct sfont *f = &sysui_f_small;
    int w = su_text_w(f, d.text) + 4;
    if (w > DEV_W_MAX) w = DEV_W_MAX;
    memset(pixels, 0, sizeof pixels);
    struct surf s = { pixels, w, DEV_H, w };
    su_text(&s, f, 2, (DEV_H - f->line) / 2, d.text, 0xffffffu, w - 2);
    // drawn white over black: the coverage is the red channel. White at 50 %,
    // straight alpha, so it blends with whatever is underneath.
    for (int i = 0; i < w * DEV_H; i++) {
        uint32_t a = (pixels[i] >> 16) & 0xff;
        pixels[i] = a ? ((a * 128 / 255) << 24) | 0xffffffu : 0;
    }
    dcache_clean_range(pixels, (unsigned long)w * DEV_H * 4);
    d.w = w;
    d.painted = 1;
}

static void hide(void)
{
    if (d.on_screen) hvs_set_overlay(DEV_OV_SLOT, 0, 0, 0, 0, 0, 0);
    d.on_screen = 0;
}

void dev_overlay_prepare(void)
{
    if (!__atomic_load_n(&d.want, __ATOMIC_ACQUIRE)) { hide(); return; }
    int repainted = 0;
    if (!__atomic_load_n(&d.painted, __ATOMIC_ACQUIRE)) { paint(); repainted = 1; }
    unsigned sw = 0, sh = 0;
    hvs_screen_size(&sw, &sh);
    if ((int)sw < d.w + 2 * DEV_MARGIN_X || (int)sh < DEV_H + DEV_BOTTOM) { hide(); return; }
    int x = (int)sw - DEV_MARGIN_X - d.w, y = (int)sh - DEV_BOTTOM - DEV_H;
    // clear of the performance overlay (slot 7) when it sits in this corner
    int px, py;
    unsigned pw, ph;
    if (hvs_overlay_rect(7, &px, &py, &pw, &ph) &&
        x < px + (int)pw && px < x + d.w && y < py + (int)ph && py < y + DEV_H)
        y = py - DEV_GAP - DEV_H;
    if (y < 0) { hide(); return; }
    if (repainted || !d.on_screen || x != d.x || y != d.y) {
        hvs_set_overlay_argb(DEV_OV_SLOT, 1);
        hvs_set_overlay(DEV_OV_SLOT, pixels, (unsigned)d.w, DEV_H, (unsigned)d.w * 4, x, y);
        d.on_screen = 1; d.x = x; d.y = y;
    }
}
