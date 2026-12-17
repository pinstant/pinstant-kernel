// hvsview.c - see hvsview.h. GPL-2.0-or-later. Agent D.
#include "hvsview.h"

int hvsview_beside(uint32_t w, uint32_t h, uint32_t panel, struct hvs_view_rect *r)
{
    if (!r || !panel || panel >= w || !h) return 0;
    uint32_t fw = w - panel, fh = ((uint64_t)h * fw + w / 2) / w;
    if (!fh) return 0;
    *r = (struct hvs_view_rect){0, (int32_t)((h - fh) / 2), fw, fh};
    return 1;
}

// The same display-list fields as hvs.c (vc4_regs.h).
#define CTL0_VALID          (1u << 30)
#define CTL0_SIZE(n)        ((uint32_t)(n) << 24)
#define CTL0_ORDER_ARGB     (2u << 13)
#define CTL0_FMT_RGBA8888   7u
#define CTL0_SCL0(v)        ((uint32_t)(v) << 5)     // SCALER_CTL0_SCL0
#define CTL0_SCL1(v)        ((uint32_t)(v) << 8)     // SCALER_CTL0_SCL1
#define CTL5_UNITY          (1u << 15)
#define CTL5_ALPHA_EXPAND   (1u << 12)
#define CTL5_RGB_EXPAND     (1u << 11)
#define CTL2_ALPHA_FIXED    (1u << 30)
#define CTL2_ALPHA_MIX      (1u << 28)
#define CTL2_ALPHA(a12)     ((uint32_t)(a12) << 4)
#define POS(a, b)           ((uint32_t)(a) | ((uint32_t)(b) << 16))
#define CONTEXT             0xC0C0C0C0u
#define PPF_AGC             (1u << 30)
#define BUS(p)              ((uint32_t)((p) | 0xC0000000u))
// SCALER_CTL0_SCL_*: indexed [x mode][y mode]
static const uint8_t scl[2][2] = {
    { 0 /* H_PPF_V_PPF */, 2 /* H_PPF_V_TPZ */ },
    { 1 /* H_TPZ_V_PPF */, 3 /* H_TPZ_V_TPZ */ },
};

int hvsview_mode(uint32_t src, uint32_t dst)
{
    return 3 * (uint64_t)dst >= 2 * (uint64_t)src ? HVSV_PPF : HVSV_TPZ;
}

uint32_t hvsview_ppf(uint32_t src, uint32_t dst)
{
    uint32_t s16 = src << 16;
    uint32_t scale = (s16 / dst) & ~1u;
    int offset = -(1 << 6 >> 1);
    int offset2 = (int)(s16 - dst * scale) >> (16 - 6);
    int phase = offset + (offset2 >> 1);
    if (phase >= 1 << 6) phase = (1 << 6) - 1;
    return PPF_AGC | (scale << 8) | ((uint32_t)phase & 0x7F);
}

uint32_t hvsview_tpz(uint32_t src, uint32_t dst, uint32_t *recip)
{
    uint32_t scale = (src << 16) / dst;              // 16.16, > 1.5 here
    *recip = (0xFFFFFFFFu / scale) & 0xFFFFu;         // "~0 is close enough" to 1 << 32 (vc4_plane.c)
    return (scale << 8) & 0x1FFFFF00u;                // SCALER_TPZ0_SCALE, IPHASE 0
}

uint32_t hvsview_lbm_words(uint32_t sw, uint32_t dw, int xmode, int ymode)
{
    uint32_t pix = xmode == HVSV_TPZ ? dw : sw;      // pixels per line held
    uint32_t bytes = pix * (ymode == HVSV_TPZ ? 8u : 16u);
    return (bytes / 4 + 63) & ~63u;
}

int hvsview_map(const struct app_plane_hw *in, int n, uint32_t scr_w, uint32_t scr_h,
                const struct hvs_view_rect *r, uint32_t out_w, uint32_t out_h, uint32_t alpha255,
                uint32_t lbm_base, uint32_t lbm_cap, struct hvs_view_plane *out)
{
    if (!r || !r->w || !r->h || !scr_w || !scr_h || r->x < 0 || r->y < 0 ||
        (uint64_t)r->x + r->w > out_w || (uint64_t)r->y + r->h > out_h) return HVSV_E_RECT;
    if (alpha255 > 255) alpha255 = 255;
    uint32_t lbm = 0;
    int m = 0;
    for (int i = 0; i < n && m < APP_PLANES_MAX; i++) {
        const struct app_plane_hw *a = &in[i];
        if (!a->sw || !a->sh || !a->dw || !a->dh) continue;
        // edges, not sizes, are scaled: neighbouring planes still meet
        uint32_t x0 = (uint32_t)((uint64_t)a->x * r->w / scr_w), x1 = (uint32_t)(((uint64_t)a->x + a->dw) * r->w / scr_w);
        uint32_t y0 = (uint32_t)((uint64_t)a->y * r->h / scr_h), y1 = (uint32_t)(((uint64_t)a->y + a->dh) * r->h / scr_h);
        if (x1 > r->w) x1 = r->w;
        if (y1 > r->h) y1 = r->h;
        if (x1 <= x0 || y1 <= y0) continue;          // thinner than a pixel at this size
        struct hvs_view_plane *o = &out[m];
        o->addr = a->addr; o->sw = a->sw; o->sh = a->sh; o->pitch = a->pitch;
        o->x = r->x + (int32_t)x0; o->y = r->y + (int32_t)y0;
        o->dw = x1 - x0; o->dh = y1 - y0;
        o->a12 = a->a12 * alpha255 / 255;
        o->argb = a->argb; o->nearest = a->nearest;
        if (!o->a12) continue;
        if ((uint64_t)o->dw * HVSV_MAX_SHRINK < o->sw || (uint64_t)o->dh * HVSV_MAX_SHRINK < o->sh) return HVSV_E_SMALL;
        o->unity = o->sw == o->dw && o->sh == o->dh && o->a12 == 0xFFF;
        o->xmode = o->ymode = HVSV_PPF; o->lbm = 0; o->lbm_words = 0;
        if (!o->unity) {
            o->xmode = (uint8_t)hvsview_mode(o->sw, o->dw);
            o->ymode = (uint8_t)hvsview_mode(o->sh, o->dh);
            o->lbm_words = hvsview_lbm_words(o->sw, o->dw, o->xmode, o->ymode);
            if (lbm + o->lbm_words > lbm_cap) return HVSV_E_LBM;
            o->lbm = lbm_base + lbm;
            lbm += o->lbm_words;
        }
        m++;
    }
    return m;
}

int hvsview_words(uint32_t *d, const struct hvs_view_plane *p, uint32_t kern, uint32_t kern_nearest)
{
    int n = 0;
    uint32_t alpha = p->argb ? CTL2_ALPHA(p->a12) | (p->a12 != 0xFFF ? CTL2_ALPHA_MIX : 0)   // mode 0: per pixel
                             : CTL2_ALPHA_FIXED | CTL2_ALPHA(p->a12);
    if (p->unity) {
        d[n++] = CTL0_VALID | CTL0_SIZE(8) | CTL0_ORDER_ARGB | CTL0_FMT_RGBA8888 |
                 CTL5_UNITY | CTL5_ALPHA_EXPAND | CTL5_RGB_EXPAND;
        d[n++] = POS(p->x, p->y);
        d[n++] = alpha;
        d[n++] = POS(p->sw, p->sh);
        d[n++] = CONTEXT;
        d[n++] = BUS(p->addr);
        d[n++] = CONTEXT;
        d[n++] = p->pitch;
        return n;
    }
    int ppf = p->xmode == HVSV_PPF || p->ymode == HVSV_PPF;
    int words = 10 + (p->xmode == HVSV_PPF ? 1 : 2) + (p->ymode == HVSV_PPF ? 2 : 3) + (ppf ? 4 : 0);
    uint32_t s = scl[p->xmode][p->ymode];
    d[n++] = CTL0_VALID | CTL0_SIZE(words) | CTL0_ORDER_ARGB | CTL0_FMT_RGBA8888 |
             CTL0_SCL0(s) | CTL0_SCL1(s) | CTL5_ALPHA_EXPAND | CTL5_RGB_EXPAND;
    d[n++] = POS(p->x, p->y);
    d[n++] = alpha;
    d[n++] = POS(p->dw, p->dh);                      // position word 1: the scaled size
    d[n++] = POS(p->sw, p->sh);                      // position word 2: the source size
    d[n++] = CONTEXT;
    d[n++] = BUS(p->addr);
    d[n++] = CONTEXT;
    d[n++] = p->pitch;
    d[n++] = p->lbm;
    // vc4_write_scaling_parameters(): H-PPF, V-PPF + context, H-TPZ (2), V-TPZ (2) + context
    if (p->xmode == HVSV_PPF) d[n++] = hvsview_ppf(p->sw, p->dw);
    if (p->ymode == HVSV_PPF) { d[n++] = hvsview_ppf(p->sh, p->dh); d[n++] = CONTEXT; }
    if (p->xmode == HVSV_TPZ) { uint32_t rc; d[n++] = hvsview_tpz(p->sw, p->dw, &rc); d[n++] = rc; }
    if (p->ymode == HVSV_TPZ) { uint32_t rc; d[n++] = hvsview_tpz(p->sh, p->dh, &rc); d[n++] = rc; d[n++] = CONTEXT; }
    // "If any PPF setup was done, then all the kernel pointers get uploaded."
    if (ppf) for (int i = 0; i < 4; i++) d[n++] = p->nearest ? kern_nearest : kern;
    return n;
}
