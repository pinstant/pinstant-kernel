// sysui_draw.h - the mini-dash's drawing kit: anti-aliased fills, rounded
// rects and text into a plain XRGB8888 surface (the overlay plane's buffer),
// in the pinstant design system's look (same tokens as recovery.c). Agent G.
#ifndef SYSUI_DRAW_H
#define SYSUI_DRAW_H

#include <stdint.h>

// The palette (0xRRGGBB): the dashboard's theme (theme.json mode + accent,
// through guest_theme_derive, the same colours modal apps get). Dark with
// the Raspberry accent is the design-system tokens (src/ui/ui_tokens.h).
struct su_pal {
    uint32_t bg, surface, raised, well, line;   // panel, rows / cards, focused row, inset field, rules
    uint32_t text, text_dim;
    uint32_t accent, accent_hi, accent_lo, on_accent;
    uint32_t success, warning, error, fresh;   // fresh: newly found (cyan)
    int light;
};
extern struct su_pal su_pal;
struct guest_theme;
void su_pal_from_theme(const struct guest_theme *t);   // 0 = the default (dark, Raspberry)
#define SU_CARBON     (su_pal.bg)
#define SU_GRAPHITE   (su_pal.surface)
#define SU_SLATE      (su_pal.raised)
#define SU_VOID       (su_pal.well)
#define SU_LINE       (su_pal.line)
#define SU_MIST       (su_pal.text_dim)
#define SU_WHITE      (su_pal.text)
#define SU_RASP_LIGHT (su_pal.accent_hi)
#define SU_RASP_CORE  (su_pal.accent)
#define SU_RASP_DEEP  (su_pal.accent_lo)
#define SU_ON_ACCENT  (su_pal.on_accent)
#define SU_ERROR      (su_pal.error)
#define SU_SUCCESS    (su_pal.success)
#define SU_WARNING    (su_pal.warning)
#define SU_NEW        (su_pal.fresh)
uint32_t su_mix(uint32_t a, uint32_t b, unsigned t255);   // a -> b

struct surf { uint32_t *px; int w, h, stride; };   // stride in pixels

// A GPU frame (mdg.h, the mini-dash's panel only): a surface whose px is
// su_gpu_px draws into su_gpu_rec: every primitive below becomes quads and
// no pixel is touched. Anything drawing pixels itself must go through
// su_cov / su_img / su_dim / su_backdrop so both paths draw it.
struct mdg_rec;
extern uint32_t su_gpu_px[1];
extern struct mdg_rec *su_gpu_rec;
#define SU_REC(s) ((s)->px == su_gpu_px ? su_gpu_rec : (struct mdg_rec *)0)

// Coverage in one colour, pixel by pixel (shapes, the pad glyphs' text):
// begin with the box, put each pixel (box-relative), end. CPU: blends as it
// goes; GPU: a mask (cached by content).
struct su_cov { struct surf *s; int x, y, w, h; uint32_t c; uint8_t *m; };
void su_cov_begin(struct su_cov *k, struct surf *s, int x, int y, int w, int h, uint32_t c);
static inline void su_cov_put(struct su_cov *k, int i, int j, unsigned a);
void su_cov_end(struct su_cov *k);
// The same for an image with straight alpha (0xAARRGGBB per pixel).
struct su_img { struct surf *s; int x, y, w, h; uint32_t *m; };
void su_img_begin(struct su_img *k, struct surf *s, int x, int y, int w, int h);
void su_img_put(struct su_img *k, int i, int j, uint32_t argb);
void su_img_end(struct su_img *k);
// The whole surface toward c by a255 (modal scrims).
void su_dim(struct surf *s, uint32_t c, unsigned a255);
// The panel's backdrop: full (w x h, CPU) or small (sw x sh, its columns
// [cx, cx + cw) scaled bilinear to the surface; GPU). Either may be 0.
void su_backdrop(struct surf *s, const uint32_t *full, const uint32_t *small, int sw, int sh, int cx, int cw);

// Same layout as recovery_font.h's rf_glyph_t / rf_face_t.
struct sfont_glyph { unsigned int off; unsigned char w, h; signed char ox, oy; unsigned char adv; };
struct sfont { const struct sfont_glyph *g; const unsigned char *px; int size, ascent, line; };
extern struct sfont sysui_f_title, sysui_f_body, sysui_f_small;
void sysui_fonts_init(void);

void su_fill(struct surf *s, int x, int y, int w, int h, uint32_t c);
void su_rrect(struct surf *s, int x, int y, int w, int h, int r, uint32_t c);
void su_rrect_grad(struct surf *s, int x, int y, int w, int h, int r, uint32_t c0, uint32_t c1);
void su_focus_ring(struct surf *s, int x, int y, int w, int h, int r, uint32_t gap);
// y = top of the line box; returns the end x. Clipped to [x, xmax) if xmax > 0
// (cut text ends with "...").
int  su_text(struct surf *s, const struct sfont *f, int x, int y, const char *t, uint32_t c, int xmax);
int  su_text_w(const struct sfont *f, const char *t);
// Word-wrapped paragraph in [x, x+w); returns the y under it.
int  su_para(struct surf *s, const struct sfont *f, int x, int y, int w, int lh, const char *t, uint32_t c);
// Signal-strength bars (4) for rssi dBm, at (x,y) in a 24x20 box.
void su_signal(struct surf *s, int x, int y, int rssi, uint32_t on, uint32_t off);
void su_lock(struct surf *s, int x, int y, uint32_t c);          // padlock glyph, 14x18
void su_chevron(struct surf *s, int x, int y, uint32_t c);       // '>' 8x14
void su_spinner(struct surf *s, int cx, int cy, int r, long t, uint32_t c);
// The dashboard's icons (src/ui/ui_atlas.h UI_ICON_*), 28 px, from the UI
// atlas (taken once, on first use). 0 drawn; -1 when the build has no
// dashboard UI (no atlas linked).
#define SU_ICON 28
int  su_icon(struct surf *s, int icon, int x, int y, uint32_t c);
// Tint the first n rows and the remaining rows separately over a level fill.
int  su_icon_split(struct surf *s, int icon, int x, int y, int n, uint32_t upper, uint32_t lower);

static inline void su_cov_put(struct su_cov *k, int i, int j, unsigned a)
{
    if ((unsigned)i >= (unsigned)k->w || (unsigned)j >= (unsigned)k->h || !a) return;
    if (k->m) { k->m[j * k->w + i] = (uint8_t)(a > 255 ? 255 : a); return; }
    struct surf *s = k->s;
    int x = k->x + i, y = k->y + j;
    if (SU_REC(s) || (unsigned)x >= (unsigned)s->w || (unsigned)y >= (unsigned)s->h) return;
    uint32_t *p = s->px + y * s->stride + x;
    *p = a >= 255 ? (k->c & 0xFFFFFF) : su_mix(*p, k->c, a);
}

#endif
