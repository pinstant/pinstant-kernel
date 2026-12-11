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

#endif
