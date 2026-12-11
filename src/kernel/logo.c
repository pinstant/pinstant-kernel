// Boot screen (CPU framebuffer): the pinstant lockup on void, as the design
// system specifies (design/pinstant-ds/README.md "Logo"): the supplied master
// icon (logo_art.h, made by tools/make_boot_logo.py from assets/Logos - only
// scaled, never redrawn or recoloured), the wordmark under it and the tagline
// in the eyebrow style, then a progress bar in the signature gradient.
// The icon sits exactly where the GPU dashboard's splash shows it (192px,
// centred), so the hand-over to UI2 doesn't jump.
#include "logo.h"
#include "draw.h"
#include "fb.h"
#include "logo_art.h"

#define VOID_BG    0x0D0B10   // --void
#define WHITE      0xFFFFFF   // --white (wordmark)
#define RASP_LIGHT 0xC55A81   // --raspberry-light (eyebrow)
#define RASP_DEEP  0x691536   // --raspberry-deep
#define SLATE      0x2A2631   // progress track

// Fade 0..1000 over [start, start+dur].
static int fade(long t, long start, long dur)
{
    if (t <= start) return 0;
    long d = t - start;
    if (d >= dur) return 1000;
    return (int)(d * 1000 / dur);
}

static inline unsigned blend(unsigned d, unsigned s, unsigned a)   // a 0..255
{
    unsigned rb = ((s & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a)) >> 8;
    unsigned g = ((s & 0x00FF00) * a + (d & 0x00FF00) * (255 - a)) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

// ARGB image (straight alpha) at x,y, times a (0..1000).
void logo_blit_argb(int x, int y, int w, int h, const unsigned *px, int a)
{
    if (a <= 0) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if ((unsigned)yy >= height) continue;
        unsigned *row = (unsigned *)(fb + yy * pitch);
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            unsigned p = px[j * w + i], al = (p >> 24) * (unsigned)a / 1000;
            if (!al || (unsigned)xx >= width) continue;
            row[xx] = al >= 255 ? (p & 0xFFFFFF) : blend(row[xx], p, al);
        }
    }
}

// 8-bit coverage mask in one colour at x,y, times a (0..1000).
void logo_blit_mask(int x, int y, int w, int h, const unsigned char *m, unsigned color, int a)
{
    if (a <= 0) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if ((unsigned)yy >= height) continue;
        unsigned *row = (unsigned *)(fb + yy * pitch);
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            unsigned al = m[j * w + i] * (unsigned)a / 1000;
            if (!al || (unsigned)xx >= width) continue;
            row[xx] = blend(row[xx], color, al);
        }
    }
}

// The top-bar lockup (44px icon + the wordmark at its bar size), for the
// recovery screen: x,y = the icon's top left; returns the right edge.
int logo_lockup_small(int x, int y, int a)
{
    logo_blit_argb(x, y, LOGO_ICON_44_W, LOGO_ICON_44_H, logo_icon_44, a);
    int wx = x + LOGO_ICON_44_W + 12;
    logo_blit_mask(wx, y + (LOGO_ICON_44_H - LOGO_WORD_34_H) / 2, LOGO_WORD_34_W, LOGO_WORD_34_H, logo_word_34, WHITE, a);
    return wx + LOGO_WORD_34_W;
}

void logo_render(long t, int progress)
{
    int W = (int)width, H = (int)height;
    clearScreen(VOID_BG);

    // icon: on screen from the first frame (the first paint happens before
    // any slow init), centred like the UI2 splash
    int ix = (W - LOGO_ICON_192_W) / 2, iy = (H - LOGO_ICON_192_H) / 2;
    logo_blit_argb(ix, iy, LOGO_ICON_192_W, LOGO_ICON_192_H, logo_icon_192, 1000);

    // wordmark and tagline under it
    int wy = iy + LOGO_ICON_192_H + 40;
    logo_blit_mask((W - LOGO_WORD_72_W) / 2, wy, LOGO_WORD_72_W, LOGO_WORD_72_H, logo_word_72, WHITE, fade(t, 150, 350));
    logo_blit_mask((W - LOGO_TAGLINE_W) / 2, wy + LOGO_WORD_72_H + 28, LOGO_TAGLINE_W, LOGO_TAGLINE_H, logo_tagline,
                   RASP_LIGHT, fade(t, 450, 350));

    // progress: track + the signature gradient, deep to light (README)
    if (progress > 0) {
        int bw = 360, bh = 6, bx = (W - bw) / 2, by = H - 160;
        int a = fade(t, 200, 300);
        fillRoundRect(bx, by, bw, bh, bh / 2, mixColor(VOID_BG, SLATE, a));
        int fw = bw * progress / 1000;
        for (int i = 0; i < fw; i++) {
            unsigned c = mixColor(RASP_DEEP, RASP_LIGHT, i * 1000 / bw);
            fillRect(bx + i, by + (i < 3 || i >= bw - 3 ? 1 : 0), 1, bh - (i < 3 || i >= bw - 3 ? 2 : 0),
                     mixColor(VOID_BG, c, a));
        }
    }
}

/* Overlay the existing master lockup, aligned to the supplied GIF icon.
 * Coordinates are in its 640x360 composition, aspect-fitted by the caller. */
static void motion_art(int x, int y, int w, int h, const unsigned *px,
                       const unsigned char *mask, int sw, int sh, unsigned color, int a)
{
    if (a <= 0 || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if ((unsigned)yy >= height) continue;
        unsigned *row = (unsigned *)(fb + yy * pitch);
        int sy = j * sh / h;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if ((unsigned)xx >= width) continue;
            int off = sy * sw + i * sw / w;
            unsigned p = px ? px[off] : color;
            unsigned al = (px ? p >> 24 : mask[off]) * (unsigned)a / 1000;
            if (al) row[xx] = al == 255 ? p & 0xffffff : blend(row[xx], p, al);
        }
    }
}
void logo_motion_lockup(int x, int y, int w, int h, int a)
{
    // The new supplied animation already resolves to the glowing master bolt.
    // Do not cover it with the opaque rounded-square icon from the old clip.
    int wh = 28 * h / 360, ww = wh * LOGO_WORD_72_W / LOGO_WORD_72_H;
    motion_art(x + (w - ww) / 2, y + 296 * h / 360, ww, wh,
        0, logo_word_72, LOGO_WORD_72_W, LOGO_WORD_72_H, WHITE, a);
    int th = 6 * h / 360, tw = th * LOGO_TAGLINE_W / LOGO_TAGLINE_H;
    motion_art(x + (w - tw) / 2, y + 334 * h / 360, tw, th,
        0, logo_tagline, LOGO_TAGLINE_W, LOGO_TAGLINE_H, RASP_LIGHT, a);
}
