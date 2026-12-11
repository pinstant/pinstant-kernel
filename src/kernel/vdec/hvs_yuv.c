// hvs_yuv.c - HVS5 dlist entry for a SAND128 YUV 4:2:0 plane. See hvs_yuv.h.
//
// Word layouts, the channel order (CbCr = channel 0, Y = channel 1), the
// scaling-mode choice, PPF/TPZ words, LBM sizing and the colour matrices
// follow Linux drivers/gpu/drm/vc4 (vc4_plane.c, vc4_regs.h), GPL-2.0.
// SPDX-License-Identifier: GPL-2.0-only

#include "hvs_yuv.h"

#if USE_VDEC

#define CTL0_VALID          (1u << 30)
#define CTL0_SIZE(n)        ((uint32_t)(n) << 24)
#define CTL0_TILING(t)      ((uint32_t)(t) << 20)
#define TILING_128B         2u
#define CTL0_ORDER(o)       ((uint32_t)(o) << 13)
#define ORDER_XYCBCR        0u
#define CTL0_SCL1(s)        ((uint32_t)(s) << 8)
#define CTL0_SCL0(s)        ((uint32_t)(s) << 5)
#define FMT_H264            12u        // HVS_PIXEL_FORMAT_H264: 8-bit SAND YUV 4:2:0
#define CTL5_UNITY          (1u << 15)
#define CTL5_ALPHA_EXPAND   (1u << 12)
#define CTL5_RGB_EXPAND     (1u << 11)
#define CTL2_ALPHA_FIXED    (1u << 30)
#define CTL2_ALPHA(a)       (((uint32_t)(a) & 0xFFF) << 4)
#define CONTEXT             0xC0C0C0C0u
#define PPF_AGC             (1u << 30)
#define PHASE_BITS          6
#define BUS(p)              ((uint32_t)((uint64_t)(p) | 0xC0000000ull))

enum { SC_NONE, SC_TPZ, SC_PPF };

// SCALER_CTL0_SCL_* for (x mode, y mode)
static uint32_t scl_field(int x, int y)
{
    if (x == SC_PPF && y == SC_PPF) return 0;
    if (x == SC_TPZ && y == SC_PPF) return 1;
    if (x == SC_PPF && y == SC_TPZ) return 2;
    if (x == SC_TPZ && y == SC_TPZ) return 3;
    if (x == SC_PPF && y == SC_NONE) return 4;
    if (x == SC_NONE && y == SC_PPF) return 5;
    if (x == SC_NONE && y == SC_TPZ) return 6;
    if (x == SC_TPZ && y == SC_NONE) return 7;
    return 0;                       // unity: handled by CTL5_UNITY
}

// vc4_get_scaling_mode(); src in 16.16
static int scaling_mode(uint32_t src, uint32_t dst)
{
    if (dst == src >> 16) return SC_NONE;
    if (src <= (1u << 16)) return SC_TPZ;
    if (3 * dst >= 2 * (src >> 16)) return SC_PPF;
    return SC_TPZ;
}

// vc4_write_ppf(); xy = src origin in 16.16, chroma siting 0 (left/top)
static uint32_t ppf(uint32_t src, uint32_t dst, uint32_t xy, int chroma)
{
    uint32_t scale = src / dst;
    int32_t offset;
    if (chroma) {
        offset = (int32_t)((xy & 0x1ffff) >> (16 - PHASE_BITS) >> 1);
        offset += -(1 << PHASE_BITS >> 2);
    } else {
        offset = (int32_t)((xy & 0xffff) >> (16 - PHASE_BITS));
        offset += -(1 << PHASE_BITS >> 1);
        scale &= ~1u;
    }
    int32_t offset2 = (int32_t)(src - dst * scale);
    offset2 >>= 16 - PHASE_BITS;
    int32_t phase = offset + (offset2 >> 1);
    if (phase >= 1 << PHASE_BITS) phase = (1 << PHASE_BITS) - 1;
    phase &= 0x7F;
    return PPF_AGC | ((scale & 0x1FFFF) << 8) | (uint32_t)phase;
}

// vc4_write_tpz()
static int tpz(volatile uint32_t *d, uint32_t src, uint32_t dst)
{
    uint32_t scale, recip;
    if ((dst << 16) < src) {
        scale = src / dst;
        recip = ~0u / scale;
    } else {
        scale = (1u << 16) + 1;
        recip = (1u << 16) - 1;
    }
    d[0] = scale << 8;
    d[1] = recip;
    return 2;
}

// colorspace_coeffs[range][encoding] (vc4_plane.c / vc4_regs.h)
static const uint32_t csc[2][2][3] = {
    { { 0x00f00000, 0xe73304a8, 0x00066604 },      // limited, BT.601
      { 0x00f00000, 0xf27784a8, 0x00072e1d } },    // limited, BT.709
    { { 0x00000000, 0xea349400, 0x00059dc6 },      // full, JFIF
      { 0x00000000, 0xf4388400, 0x00064ddb } },    // full, BT.709
};

struct geom {
    uint32_t src_w[2], src_h[2];    // 16.16; [0] luma, [1] chroma
    int xs[2], ys[2];
    int unity;
};

static int setup(const struct hvs_yuv *p, struct geom *g)
{
    if (!p->src_w || !p->src_h || !p->dst_w || !p->dst_h || p->dst_x < 0 || p->dst_y < 0 ||
        p->dst_w > 4096 || p->dst_h > 4096 || p->col_height == 0 || p->col_height > 0xFFFF)
        return -1;
    g->src_w[0] = p->src_w << 16;
    g->src_h[0] = p->src_h << 16;
    g->src_w[1] = g->src_w[0] / 2;
    g->src_h[1] = g->src_h[0] / 2;
    for (int i = 0; i < 2; i++) {
        g->xs[i] = scaling_mode(g->src_w[i], p->dst_w);
        g->ys[i] = scaling_mode(g->src_h[i], p->dst_h);
    }
    g->unity = g->xs[0] == SC_NONE && g->ys[0] == SC_NONE;
    // YUV needs both chroma scalers on, even at a 2:1 ratio
    if (g->xs[1] == SC_NONE) g->xs[1] = SC_PPF;
    if (g->ys[1] == SC_NONE) g->ys[1] = SC_PPF;
    return 0;
}

uint32_t hvs_yuv_lbm_words(const struct hvs_yuv *p)
{
    struct geom g;
    if (setup(p, &g)) return 0;
    if (g.ys[0] == SC_NONE && g.ys[1] == SC_NONE) return 0;
    uint32_t ppl = g.xs[0] == SC_TPZ ? p->dst_w : p->src_w;
    uint32_t lbm = ppl * 16;                // YUV: 16 per pixel (__vc4_lbm_size)
    lbm = (lbm + 127) & ~127u;              // hvs5: 128-byte units
    lbm /= 4;                               // 4 pixels per word
    return (lbm + 63) & ~63u;               // vc4_plane_allocate_lbm() alignment
}

static int scaling_words(volatile uint32_t *d, const struct geom *g, const struct hvs_yuv *p, int ch)
{
    int n = 0;
    uint32_t sx = p->src_x << 16, sy = p->src_y << 16;
    if (g->xs[ch] == SC_PPF) d[n++] = ppf(g->src_w[ch], p->dst_w, sx, ch);
    if (g->ys[ch] == SC_PPF) { d[n++] = ppf(g->src_h[ch], p->dst_h, sy, ch); d[n++] = CONTEXT; }
    if (g->xs[ch] == SC_TPZ) n += tpz(d + n, g->src_w[ch], p->dst_w);
    if (g->ys[ch] == SC_TPZ) { n += tpz(d + n, g->src_h[ch], p->dst_h); d[n++] = CONTEXT; }
    return n;
}

int hvs_yuv_plane(volatile uint32_t *d, const struct hvs_yuv *p)
{
    struct geom g;
    if (setup(p, &g)) return 0;

    // start pointers for the crop origin (vc4_plane_mode_set, SAND branch)
    uint32_t pitch = p->col_height;         // SCALER_TILE_HEIGHT
    uint32_t tile = p->src_x / 128, xo = p->src_x % 128;
    uint64_t yoff = (uint64_t)pitch * tile * 128 + (uint64_t)p->src_y * 128 + xo;
    uint64_t coff = (uint64_t)pitch * tile * 128 + (uint64_t)(p->src_y / 2) * 128 + (xo & ~1u);

    uint32_t w = p->src_w, h = p->src_h;
    int n = 0;
    d[n++] = CTL0_VALID | CTL0_ORDER(ORDER_XYCBCR) | FMT_H264 | CTL0_TILING(TILING_128B) |
             (g.unity ? CTL5_UNITY : 0) |
             CTL0_SCL0(scl_field(g.xs[1], g.ys[1])) |      // channel 0 = CbCr
             CTL0_SCL1(scl_field(g.xs[0], g.ys[0])) |      // channel 1 = Y
             CTL5_ALPHA_EXPAND | CTL5_RGB_EXPAND;          // size patched in below
    d[n++] = (uint32_t)p->dst_x | ((uint32_t)p->dst_y << 16);                       // POS0
    d[n++] = CTL2_ALPHA_FIXED | CTL2_ALPHA(p->alpha12);                              // CTL2
    if (!g.unity) d[n++] = (p->dst_w & 0x1FFF) | ((p->dst_h & 0x1FFF) << 16);       // POS1
    d[n++] = (w & 0x1FFF) | ((h & 0x1FFF) << 16);                                    // POS2
    d[n++] = CONTEXT;                                                                // POS3
    d[n++] = BUS(p->y_phys + yoff);
    d[n++] = BUS(p->c_phys + coff);
    d[n++] = CONTEXT;
    d[n++] = CONTEXT;
    d[n++] = pitch;                                                                  // pitch 0
    d[n++] = pitch;                                                                  // pitch 1
    const uint32_t *m = csc[p->full_range ? 1 : 0][p->matrix == HVS_YUV_BT601 ? 0 : 1];
    d[n++] = m[0];
    d[n++] = m[1];
    d[n++] = m[2];
    if (g.ys[0] != SC_NONE || g.ys[1] != SC_NONE)
        d[n++] = p->lbm_base;
    n += scaling_words(d + n, &g, p, 1);    // CbCr first (channel 0)
    n += scaling_words(d + n, &g, p, 0);    // then Y
    int any_ppf = g.xs[0] == SC_PPF || g.ys[0] == SC_PPF || g.xs[1] == SC_PPF || g.ys[1] == SC_PPF;
    if (any_ppf)
        for (int i = 0; i < 4; i++) d[n++] = p->kernel_off & 0x3FFF;   // HPPF/VPPF x 2
    d[0] |= CTL0_SIZE(n);
    return n;
}

#endif /* USE_VDEC */
