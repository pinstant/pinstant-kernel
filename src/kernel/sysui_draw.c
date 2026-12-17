// sysui_draw.c - the mini-dash's drawing kit (sysui_draw.h). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "sysui_draw.h"
#include "mdg.h"
#include "guest.h"
#include "../ui/ui_atlas.h"
#include "../ui/ui_tokens.h"

static inline float sq_root(float x)
{
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

static inline uint32_t blend(uint32_t d, uint32_t s, unsigned a)   // a 0..255
{
    uint32_t rb = ((s & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a)) >> 8;
    uint32_t g = ((s & 0x00FF00) * a + (d & 0x00FF00) * (255 - a)) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

static inline void put(struct surf *s, int x, int y, uint32_t c, unsigned a)
{
    if ((unsigned)x >= (unsigned)s->w || (unsigned)y >= (unsigned)s->h || !a) return;
    uint32_t *p = s->px + y * s->stride + x;
    *p = a >= 255 ? c : blend(*p, c, a);
}

uint32_t su_mix(uint32_t a, uint32_t b, unsigned t) { return blend(a, b, t > 255 ? 255 : t); }

// ---- palette --------------------------------------------------------------
struct su_pal su_pal = { 0x17141C, 0x25212B, 0x39333F, 0x0D0B10, 0x4A4351, 0xFFFFFF, 0xB8B2C0,
                         0xA32258, 0xC55A81, 0x691536, 0xFFFFFF, 0x48C78E, 0xF2B84B, 0xF06464, TK_CYAN & 0xFFFFFF, 0 };

void su_pal_from_theme(const struct guest_theme *t)
{
    struct guest_theme d;
    if (!t) { guest_theme_derive(GUEST_THEME_DARK, GUEST_ACCENT_DEFAULT, &d); t = &d; }
    const uint32_t *c = t->color;
    struct su_pal p;
    p.light = t->mode == GUEST_THEME_LIGHT;
    p.bg = c[GTC_BG] & 0xFFFFFF; p.surface = c[GTC_SURFACE] & 0xFFFFFF; p.raised = c[GTC_RAISED] & 0xFFFFFF;
    p.line = c[GTC_LINE] & 0xFFFFFF;
    p.well = p.light ? p.raised : 0x0D0B10;                  // Void (dark) / Graphite-light (light)
    p.text = p.light ? c[GTC_TEXT] & 0xFFFFFF : 0xFFFFFF;    // the dashboard's ink (TK_INK)
    p.text_dim = c[GTC_TEXT_DIM] & 0xFFFFFF;
    p.accent = c[GTC_ACCENT] & 0xFFFFFF; p.accent_hi = c[GTC_ACCENT_HI] & 0xFFFFFF; p.accent_lo = c[GTC_ACCENT_LO] & 0xFFFFFF;
    p.on_accent = c[GTC_ON_ACCENT] & 0xFFFFFF;
    // a design-system accent: its exact shades (light / deep; "ink" is the
    // focus ring and accent text on the light theme), as the dashboard draws them
#define SU_ACC(i_, id_, name_, lt_, core_, deep_, on_, ink_)     if (p.accent == ((core_) & 0xFFFFFF)) { p.accent_hi = (p.light ? (ink_) : (lt_)) & 0xFFFFFF; p.accent_lo = (deep_) & 0xFFFFFF; p.on_accent = (on_) & 0xFFFFFF; } else
    TK_ACCENTS(SU_ACC) {}
#undef SU_ACC
    // status colours: the tokens' text variants (darker on light)
    p.success = p.light ? 0x1A7F52 : 0x48C78E;
    p.warning = p.light ? 0x9A6700 : 0xF2B84B;
    p.error   = p.light ? 0xC62F2F : 0xF06464;
    p.fresh   = (p.light ? TK_LIGHT_CYAN_TEXT : TK_CYAN) & 0xFFFFFF;   // newly found: the design system's cyan
    su_pal = p;
}

// A GPU frame: the primitive goes to it, clipped to this surface.
uint32_t su_gpu_px[1];
struct mdg_rec *su_gpu_rec;
static inline struct mdg_rec *gpu(struct surf *s) { struct mdg_rec *r = SU_REC(s); if (r) mdg_clip(r, s->w, s->h); return r; }

void su_fill(struct surf *s, int x, int y, int w, int h, uint32_t c)
{
    if (gpu(s)) { mdg_fill(SU_REC(s), x, y, w, h, c, 255); return; }
    int x0 = x < 0 ? 0 : x, x1 = x + w > s->w ? s->w : x + w;
    int y0 = y < 0 ? 0 : y, y1 = y + h > s->h ? s->h : y + h;
    for (int j = y0; j < y1; j++) {
        uint32_t *row = s->px + j * s->stride;
        for (int i = x0; i < x1; i++) row[i] = c;
    }
}

static void rrect_any(struct surf *s, int x, int y, int w, int h, int r, uint32_t c0, uint32_t c1, int grad)
{
    if (w <= 0 || h <= 0) return;
    if (gpu(s)) { mdg_rrect(SU_REC(s), x, y, w, h, r, c0, c1, grad); return; }
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if ((unsigned)yy >= (unsigned)s->h) continue;
        float dy = 0;
        if (j < r) dy = (float)r - (j + 0.5f);
        else if (j >= h - r) dy = (j + 0.5f) - (float)(h - r);
        for (int i = 0; i < w; i++) {
            float dx = 0;
            if (i < r) dx = (float)r - (i + 0.5f);
            else if (i >= w - r) dx = (i + 0.5f) - (float)(w - r);
            unsigned a = 255;
            if (dx > 0 && dy > 0) {
                float d = sq_root(dx * dx + dy * dy) - (float)r;   // > 0 outside
                if (d >= 0.5f) continue;
                if (d > -0.5f) a = (unsigned)((0.5f - d) * 255.0f);
            }
            uint32_t c = grad ? blend(c0, c1, w > 1 ? (unsigned)(i * 255 / (w - 1)) : 0) : c0;
            put(s, x + i, yy, c, a);
        }
    }
}

void su_rrect(struct surf *s, int x, int y, int w, int h, int r, uint32_t c) { rrect_any(s, x, y, w, h, r, c, c, 0); }
void su_rrect_grad(struct surf *s, int x, int y, int w, int h, int r, uint32_t c0, uint32_t c1)
{
    rrect_any(s, x, y, w, h, r, c0, c1, 1);   // c0 at the left, c1 at the right
}

// Design-system focus: a 3 px gap in the surface colour, the raspberry-light
// ring out to 6 px (no glow: the panel is small and redraws must be cheap).
// ---- icons ------------------------------------------------------------------
// The atlas is only linked with the dashboard UI (UI2 builds): weak.
extern const unsigned char ui_atlas_rle[] __attribute__((weak));
extern const unsigned int ui_atlas_rle_len __attribute__((weak));
extern const unsigned short ui_icon_xy[UI_ICON_COUNT][UI_ICON_NSIZES][2] __attribute__((weak));
#define ICON_SIZE_IX 2                               // UI_ICON_SIZES { 18, 24, 28, ... }
static unsigned char ic_a[UI_ICON_COUNT][SU_ICON * SU_ICON];
static int ic_state;                                 // 0 not taken, 1 ready, -1 no atlas

// One pass over the RLE atlas (run-1, alpha pairs, row-major 2048 wide),
// copying only the 28 px icon cells; runs on rows without an icon are
// skipped whole. A few ms, once.
static void icons_take(void)
{
    if (!ui_atlas_rle || !&ui_atlas_rle_len || !ui_icon_xy) { ic_state = -1; return; }
    static unsigned char rowmask[UI_ATLAS_H];
    for (int i = 0; i < UI_ICON_COUNT; i++)
        for (int y = 0; y < SU_ICON; y++) {
            int ry = ui_icon_xy[i][ICON_SIZE_IX][1] + y;
            if (ry >= 0 && ry < UI_ATLAS_H) rowmask[ry] = 1;
        }
    unsigned n = 0, total = UI_ATLAS_W * UI_ATLAS_H;
    for (unsigned k = 0; k + 1 < ui_atlas_rle_len && n < total; k += 2) {
        unsigned run = ui_atlas_rle[k] + 1u, a = ui_atlas_rle[k + 1];
        unsigned end = n + run;
        if (a) {
            unsigned y0 = n / UI_ATLAS_W, y1 = (end - 1) / UI_ATLAS_W;
            for (unsigned y = y0; y <= y1 && y < UI_ATLAS_H; y++) {
                if (!rowmask[y]) continue;
                unsigned r0 = y * UI_ATLAS_W, xs = n > r0 ? n - r0 : 0, xe = end - r0 < UI_ATLAS_W ? end - r0 : UI_ATLAS_W;
                for (int i = 0; i < UI_ICON_COUNT; i++) {
                    unsigned ix = ui_icon_xy[i][ICON_SIZE_IX][0], iy = ui_icon_xy[i][ICON_SIZE_IX][1];
                    if (y < iy || y >= iy + SU_ICON || xe <= ix || xs >= ix + SU_ICON) continue;
                    unsigned a0 = xs > ix ? xs : ix, a1 = xe < ix + SU_ICON ? xe : ix + SU_ICON;
                    memset(&ic_a[i][(y - iy) * SU_ICON + (a0 - ix)], (int)a, a1 - a0);
                }
            }
        }
        n = end;
    }
    ic_state = 1;
}

int su_icon_split(struct surf *s, int icon, int x, int y, int n, uint32_t upper, uint32_t lower)
{
    if (!ic_state) icons_take();
    if (ic_state < 0 || icon < 0 || icon >= UI_ICON_COUNT) return -1;
    const unsigned char *a = ic_a[icon];
    if (n < 0) n = 0;
    if (n > SU_ICON || upper == lower) n = SU_ICON;
    struct mdg_rec *rec = gpu(s);
    if (rec) {
        if (n) mdg_mask(rec, x, y, SU_ICON, n, a, SU_ICON, upper, 1);
        if (n < SU_ICON) mdg_mask(rec, x, y + n, SU_ICON, SU_ICON - n, a + n * SU_ICON, SU_ICON, lower, 1);
    } else {
        for (int j = 0; j < SU_ICON; j++)
            for (int i = 0; i < SU_ICON; i++) put(s, x + i, y + j, j < n ? upper : lower, a[j * SU_ICON + i]);
    }
    return 0;
}
int su_icon(struct surf *s, int icon, int x, int y, uint32_t c)
{
    return su_icon_split(s, icon, x, y, SU_ICON, c, c);
}

void su_focus_ring(struct surf *s, int x, int y, int w, int h, int r, uint32_t gap)
{
    su_rrect(s, x - 6, y - 6, w + 12, h + 12, r + 6, SU_RASP_LIGHT);
    su_rrect(s, x - 3, y - 3, w + 6, h + 6, r + 3, gap);
}

// ---- text ----------------------------------------------------------------
static const struct sfont_glyph *glyph(const struct sfont *f, unsigned char ch)
{
    if (ch == 0xB7) ch = 127;                      // middle dot
    if (ch < 32 || ch > 127) ch = '?';
    return &f->g[ch - 32];
}

// UTF-8 "\xC2\xB7" (a middle dot) is drawn as the font's 0xB7, not "?" + dot
static int utf8_lead(const char *t) { return (unsigned char)t[0] == 0xC2 && (unsigned char)t[1] == 0xB7; }

int su_text_w(const struct sfont *f, const char *t)
{
    int w = 0;
    for (; *t; t++) if (!utf8_lead(t)) w += glyph(f, (unsigned char)*t)->adv;
    return w;
}

static int draw_glyph(struct surf *s, const struct sfont *f, int x, int y, unsigned char ch, uint32_t c)
{
    const struct sfont_glyph *g = glyph(f, ch);
    const unsigned char *m = f->px + g->off;
    if (gpu(s)) { mdg_mask(SU_REC(s), x + g->ox, y + g->oy, g->w, g->h, m, g->w, c, 1); return g->adv; }
    for (int j = 0; j < g->h; j++)
        for (int i = 0; i < g->w; i++)
            if (m[j * g->w + i]) put(s, x + g->ox + i, y + g->oy + j, c, m[j * g->w + i]);
    return g->adv;
}

int su_text(struct surf *s, const struct sfont *f, int x, int y, const char *t, uint32_t c, int xmax)
{
    if (xmax > 0 && x + su_text_w(f, t) > xmax) {
        int dots = 3 * glyph(f, '.')->adv;
        for (; *t; t++) {
            if (utf8_lead(t)) continue;
            int a = glyph(f, (unsigned char)*t)->adv;
            if (x + a + dots > xmax) break;
            x += draw_glyph(s, f, x, y, (unsigned char)*t, c);
        }
        for (int i = 0; i < 3; i++) x += draw_glyph(s, f, x, y, '.', c);
        return x;
    }
    for (; *t; t++) if (!utf8_lead(t)) x += draw_glyph(s, f, x, y, (unsigned char)*t, c);
    return x;
}

int su_para(struct surf *s, const struct sfont *f, int x, int y, int w, int lh, const char *t, uint32_t c)
{
    char line[160];
    while (*t) {
        int n = 0, last_sp = -1;
        while (t[n] && n < (int)sizeof line - 1) {
            line[n] = t[n];
            line[n + 1] = 0;
            if (t[n] == ' ') last_sp = n;
            if (su_text_w(f, line) > w && last_sp > 0) { n = last_sp; break; }
            n++;
        }
        line[n] = 0;
        su_text(s, f, x, y, line, c, 0);
        y += lh;
        t += n;
        while (*t == ' ') t++;
    }
    return y;
}

// ---- icons ---------------------------------------------------------------
void su_signal(struct surf *s, int x, int y, int rssi, uint32_t on, uint32_t off)
{
    int lit = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1;
    for (int b = 0; b < 4; b++) {
        int bh = 5 + b * 5;
        su_rrect(s, x + b * 6, y + 20 - bh, 4, bh, 1, b < lit ? on : off);
    }
}

void su_lock(struct surf *s, int x, int y, uint32_t c)
{
    // shackle: a ring's upper half, then the body
    struct su_cov k;
    su_cov_begin(&k, s, x, y, 14, 9, c);
    for (int j = 0; j < 9; j++)
        for (int i = 0; i < 14; i++) {
            float dx = i + 0.5f - 7, dy = j + 0.5f - 8;
            float d = sq_root(dx * dx + dy * dy);
            if (d > 3.2f && d < 5.6f) su_cov_put(&k, i, j, 255);
        }
    su_cov_end(&k);
    su_rrect(s, x, y + 8, 14, 10, 2, c);
}

void su_chevron(struct surf *s, int x, int y, uint32_t c)
{
    for (int j = 0; j < 14; j++) {
        int cx = j < 7 ? j : 13 - j;
        su_fill(s, x + cx, y + j, 3, 1, c);
    }
}

// Indeterminate spinner: 8 dots round a circle, the lit one moving.
void su_spinner(struct surf *s, int cx, int cy, int r, long t, uint32_t c)
{
    static const signed char ux[8] = { 0, 71, 100, 71, 0, -71, -100, -71 };
    static const signed char uy[8] = { -100, -71, 0, 71, 100, 71, 0, -71 };
    int lit = (int)((t / 100) & 7);
    for (int k = 0; k < 8; k++) {
        int age = (lit - k + 8) & 7;
        uint32_t col = blend(SU_SLATE, c, (unsigned)(255 - age * 30));
        su_rrect(s, cx + ux[k] * r / 100 - 3, cy + uy[k] * r / 100 - 3, 6, 6, 3, col);
    }
}

// ---- pixels both ways (sysui_draw.h) -------------------------------------------
void su_cov_begin(struct su_cov *k, struct surf *s, int x, int y, int w, int h, uint32_t c)
{
    *k = (struct su_cov){ s, x, y, w > 0 ? w : 0, h > 0 ? h : 0, c, 0 };
    if (SU_REC(s) && k->w && k->h) {
        k->m = mdg_scratch(SU_REC(s), (uint32_t)(k->w * k->h));
        if (!k->m) k->w = k->h = 0;              // the frame is over its budget: it is redrawn by the CPU
    }
}
void su_cov_end(struct su_cov *k)
{
    if (k->m && gpu(k->s)) mdg_mask(SU_REC(k->s), k->x, k->y, k->w, k->h, k->m, k->w, k->c, 0);
    k->m = 0;
}

void su_img_begin(struct su_img *k, struct surf *s, int x, int y, int w, int h)
{
    *k = (struct su_img){ s, x, y, w > 0 ? w : 0, h > 0 ? h : 0, 0 };
    if (SU_REC(s) && k->w && k->h) {
        k->m = mdg_scratch(SU_REC(s), (uint32_t)(k->w * k->h) * 4u);
        if (!k->m) k->w = k->h = 0;
    }
}
void su_img_put(struct su_img *k, int i, int j, uint32_t argb)
{
    if ((unsigned)i >= (unsigned)k->w || (unsigned)j >= (unsigned)k->h) return;
    if (k->m) { k->m[j * k->w + i] = argb; return; }
    if (!SU_REC(k->s)) put(k->s, k->x + i, k->y + j, argb & 0xFFFFFF, argb >> 24);
}
void su_img_end(struct su_img *k)
{
    if (k->m && gpu(k->s))
        mdg_image(SU_REC(k->s), k->x, k->y, k->w, k->h, k->m, k->w, k->h, k->w, 0, 0, (float)k->w, (float)k->h, 1);
    k->m = 0;
}

void su_dim(struct surf *s, uint32_t c, unsigned a255)
{
    if (gpu(s)) { mdg_fill(SU_REC(s), 0, 0, s->w, s->h, c, a255); return; }
    for (int yy = 0; yy < s->h; yy++)
        for (int xx = 0; xx < s->w; xx++) { uint32_t *p = &s->px[yy * s->stride + xx]; *p = su_mix(*p, c, a255); }
}

void su_backdrop(struct surf *s, const uint32_t *full, const uint32_t *small, int sw, int sh, int cx, int cw)
{
    if (gpu(s)) {
        if (small && sw > 0 && sh > 0 && cw > 0)
            mdg_image(SU_REC(s), 0, 0, s->w, s->h, small, sw, sh, sw, (float)cx, 0, (float)(cx + cw), (float)sh, 0);
        else su_fill(s, 0, 0, s->w, s->h, SU_CARBON);
        return;
    }
    if (full) for (int j = 0; j < s->h; j++) memcpy(s->px + (size_t)j * s->stride, full + (size_t)j * s->w, (size_t)s->w * 4);
    else su_fill(s, 0, 0, s->w, s->h, SU_CARBON);
}
