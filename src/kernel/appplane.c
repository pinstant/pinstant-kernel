// appplane.c - see appplane.h. GPL-2.0-or-later. Agent A.
#include "appplane.h"
#include <string.h>

#define MAX_SRC 4096
#define MAX_DST 16384             // screen rectangles: keeps the 64-bit maths small

void appplane_fit(uint32_t sw, uint32_t sh, uint32_t scr_w, uint32_t scr_h,
                  int32_t *x, int32_t *y, uint32_t *w, uint32_t *h)
{
    uint32_t dw, dh;
    if ((uint64_t)scr_w * sh <= (uint64_t)scr_h * sw) { dw = scr_w; dh = (uint32_t)((uint64_t)sh * scr_w / sw); }
    else { dh = scr_h; dw = (uint32_t)((uint64_t)sw * scr_h / sh); }
    if (!dw) dw = 1;
    if (!dh) dh = 1;
    *w = dw; *h = dh;
    *x = (int32_t)(scr_w - dw) / 2;
    *y = (int32_t)(scr_h - dh) / 2;
}

// Clip one axis: src s shown as d at position p on a screen of size n.
// Returns 0 if nothing is left; else the source start (skip) and sizes.
static int clip_axis(int64_t p, uint32_t s, uint32_t d, uint32_t n,
                     uint32_t *skip, uint32_t *s_out, int32_t *p_out, uint32_t *d_out)
{
    int64_t a = p, b = p + d;                 // shown span on screen
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (b <= a) return 0;
    // source span covering it: [floor((a-p)*s/d), ceil((b-p)*s/d))
    uint64_t s0 = (uint64_t)(a - p) * s / d;
    uint64_t s1 = ((uint64_t)(b - p) * s + d - 1) / d;
    if (s1 > s) s1 = s;
    if (s1 <= s0) s1 = s0 + 1;
    *skip = (uint32_t)s0;
    *s_out = (uint32_t)(s1 - s0);
    *p_out = (int32_t)a;
    *d_out = (uint32_t)(b - a);
    return 1;
}

int appplane_build(const struct pin_plane *planes, uint32_t count, const struct app_bo *bo,
                   uint32_t scr_w, uint32_t scr_h, uint32_t max_planes, int yuv_ok,
                   struct app_plane_set *out)
{
    memset(out, 0, sizeof *out);
    out->yuv = -1;
    if (count > APP_PLANES_MAX || (count && (!planes || !bo)) || !scr_w || !scr_h) return PIN_E_INVAL;
    uint32_t enabled = 0;
    for (uint32_t i = 0; i < count; i++) {
        const struct pin_plane *pl = &planes[i];
        if (!pl->bo_handle) continue;
        enabled++;
        if (!bo[i].ok) return PIN_E_BADF;
        if (pl->alpha > 255 || pl->filter > PIN_FILTER_SMOOTH) return PIN_E_INVAL;
        if ((pl->dst_w == 0) != (pl->dst_h == 0) || pl->dst_w > MAX_DST || pl->dst_h > MAX_DST ||
            pl->dst_x < -MAX_DST || pl->dst_x > MAX_DST || pl->dst_y < -MAX_DST || pl->dst_y > MAX_DST)
            return PIN_E_INVAL;
        if (pl->format == PIN_FMT_NV12_SAND128) {
            if (!yuv_ok || out->yuv >= 0 || enabled != 1) return PIN_E_INVAL;   // the bottom plane only
            if (!pl->src_w || !pl->src_h || pl->src_w > MAX_SRC || pl->src_h > MAX_SRC) return PIN_E_INVAL;
            out->yuv = (int)i;
            out->yuv_x = pl->dst_x; out->yuv_y = pl->dst_y; out->yuv_w = pl->dst_w; out->yuv_h = pl->dst_h;
            if (!pl->dst_w) appplane_fit(pl->src_w, pl->src_h, scr_w, scr_h, &out->yuv_x, &out->yuv_y, &out->yuv_w, &out->yuv_h);
            continue;                                // its layout: abi.c (sand_plane_ok)
        }
        if (pl->format != PIN_FMT_XRGB8888 && pl->format != PIN_FMT_ARGB8888) return PIN_E_INVAL;
        if (!pl->src_w || !pl->src_h || pl->src_w > MAX_SRC || pl->src_h > MAX_SRC) return PIN_E_INVAL;
        if (pl->pitch < pl->src_w * 4 || (pl->pitch & 3) || (pl->bo_offset & 3)) return PIN_E_INVAL;
        if ((uint64_t)pl->bo_offset + (uint64_t)pl->pitch * (pl->src_h - 1) + (uint64_t)pl->src_w * 4 > bo[i].size)
            return PIN_E_INVAL;
        int32_t x = pl->dst_x, y = pl->dst_y;
        uint32_t dw = pl->dst_w, dh = pl->dst_h;
        if (!dw) appplane_fit(pl->src_w, pl->src_h, scr_w, scr_h, &x, &y, &dw, &dh);
        if ((uint64_t)dw * 3 < (uint64_t)pl->src_w * 2 || (uint64_t)dh * 3 < (uint64_t)pl->src_h * 2)
            return PIN_E_INVAL;                      // the PPF scaler can't shrink below 2/3
        if (!pl->alpha) continue;                    // invisible: valid, not shown
        uint32_t sx, sy, sw, sh, cw, chh;
        int32_t px, py;
        if (!clip_axis(x, pl->src_w, dw, scr_w, &sx, &sw, &px, &cw) ||
            !clip_axis(y, pl->src_h, dh, scr_h, &sy, &sh, &py, &chh)) continue;   // off screen
        struct app_plane_hw *h = &out->p[out->n++];
        h->addr = bo[i].addr + pl->bo_offset + (uint64_t)sy * pl->pitch + (uint64_t)sx * 4;
        h->sw = sw; h->sh = sh; h->pitch = pl->pitch;
        h->x = px; h->y = py; h->dw = cw; h->dh = chh;
        h->a12 = pl->alpha * 0xFFFu / 255u;
        h->argb = pl->format == PIN_FMT_ARGB8888;
        h->nearest = pl->filter == PIN_FILTER_NEAREST;
        h->scaled = sw != cw || sh != chh;
        if (h->scaled) {
            uint32_t need = (sw * 4 + 63) & ~63u;
            if (out->lbm_used + need > APP_LBM_WORDS) return PIN_E_NOMEM;
            h->lbm = out->lbm_used;
            out->lbm_used += need;
        }
    }
    if (enabled > max_planes) return PIN_E_INVAL;
    return 0;
}
