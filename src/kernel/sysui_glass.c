// sysui_glass.c - the mini-dash's glass, see sysui_glass.h. GPL-2.0-or-later.
#include <stdlib.h>
#include <string.h>
#include "sysui_glass.h"
#include "rgb_filter.h"

// One screen point: the planes blended bottom to top (as hvs_planes lists them).
static uint32_t point(const struct sg_plane *pl, int n, int sx, int sy)
{
    uint32_t r = 0, g = 0, b = 0;
    for (int k = 0; k < n; k++) {
        const struct sg_plane *q = &pl[k];
        int dx = sx - q->x, dy = sy - q->y;
        if (dx < 0 || dy < 0 || dx >= (int)q->dw || dy >= (int)q->dh) continue;
        uint32_t s = *(const uint32_t *)((const uint8_t *)q->buf + (size_t)((unsigned)dy * q->sh / q->dh) * q->pitch +
                                         (size_t)((unsigned)dx * q->sw / q->dw) * 4);
        uint32_t a = q->alpha12 > 0xFFF ? 0xFFF : q->alpha12;
        if (q->argb) a = a * (s >> 24) / 255;
        if (a >= 0xFFF) { r = s >> 16 & 255; g = s >> 8 & 255; b = s & 255; continue; }
        r = ((s >> 16 & 255) * a + r * (0xFFF - a)) / 0xFFF;
        g = ((s >> 8 & 255) * a + g * (0xFFF - a)) / 0xFFF;
        b = ((s & 255) * a + b * (0xFFF - a)) / 0xFFF;
    }
    return r << 16 | g << 8 | b;
}

// Fast opaque path. The phase map preserves exactly the same area and
// rounding as the general layer compositor, even for non-integer scales.
static int opaque_blocks(const struct sg_plane *q, int rx, int ry, int rw, int rh, uint32_t *out)
{
    int x=rx-q->x, y=ry-q->y;
    if (q->argb || q->alpha12!=4095 || x<0 || y<0 || x+rw>(int)q->dw || y+rh>(int)q->dh ||
        !q->dw || !q->dh || q->sw>4096 || rw>1920 || rw<8 || rh<8) return 0;
    static uint32_t pixels[4096] __attribute__((aligned(64)));
    static uint16_t phase[1920];
    unsigned base=(unsigned)x*q->sw/q->dw;
    for (int i=0; i<rw; ++i) phase[i]=(unsigned)(x+i)*q->sw/q->dw-base;
    unsigned count=phase[rw-1]+1, previous=~0u;
    int ow=rw/8;
    uint32_t rb[240], g[240];
    for (int oy=0; oy<rh/8; ++oy) {
        for (int i=0; i<ow; ++i) { rb[i]=0x200020; g[i]=0x2000; }
        for (int j=0; j<8; ++j) {
            unsigned sy=(unsigned)(y+oy*8+j)*q->sh/q->dh;
            if (sy!=previous) {
                const uint32_t *s=(const uint32_t *)((const uint8_t *)q->buf+sy*q->pitch);
                rgb_read_row(pixels,s+base,count);
                previous=sy;
            }
            for (int i=0; i<ow; ++i) {
                unsigned rbs=0, gs=0;
                for (int k=0; k<8; ++k) {
                    uint32_t c=pixels[phase[i*8+k]];
                    rbs+=c&0xff00ff;
                    gs+=c&0xff00;
                }
                rb[i]+=rbs; g[i]+=gs;
            }
        }
        for (int i=0; i<ow; ++i) *out++=((rb[i]>>6)&0xff00ff) | ((g[i]>>6)&0xff00);
    }
    return 1;
}

void sg_sample(const struct sg_plane *pl, int n, int rx, int ry, int rw, int rh, uint32_t *out)
{
    int ow = rw / SG_SCALE, oh = rh / SG_SCALE;
    if (n && SG_SCALE == 8 && opaque_blocks(pl+n-1, rx, ry, rw, rh, out)) return;
    // The same footprint for layered surfaces. Skip occluded layers,
    // including regions outside a pinned guide or inside an opaque card.
    for (int oy = 0; oy < oh; oy++)
        for (int ox = 0; ox < ow; ox++) {
            int x = rx + ox*SG_SCALE, y = ry + oy*SG_SCALE, first=0, last=n;
            while (last) {
                const struct sg_plane *q=pl+last-1;
                if (q->x < x+SG_SCALE && q->y < y+SG_SCALE && q->x+(int)q->dw > x && q->y+(int)q->dh > y) break;
                --last;
            }
            if (!last) { out[oy*ow+ox]=0; continue; }
            const struct sg_plane *top=pl+last-1;
            if (!top->argb && top->alpha12==4095 && x>=top->x && y>=top->y &&
                x+SG_SCALE<=top->x+(int)top->dw && y+SG_SCALE<=top->y+(int)top->dh) {
                first=last-1;
                // Integer-scale game buffers have repeated output pixels.
                // Each source texel contributes equally when aligned.
                unsigned scale = top->sw == top->dw ? 1 : top->sw*2 == top->dw ? 2 : 4;
                unsigned dx = x-top->x, dy = y-top->y;
                if (top->sw*scale == top->dw && top->sh*scale == top->dh && !((dx|dy) & (scale-1))) {
                    const uint8_t *s=(const uint8_t *)top->buf + (dy/scale)*top->pitch;
                    out[oy*ow+ox]=rgb_box((const uint32_t *)s + dx/scale,top->pitch,SG_SCALE/scale);
                    continue;
                }
            }
            uint32_t r=0, g=0, b=0;
            for (int j=0; j<SG_SCALE; j++)
                for (int i=0; i<SG_SCALE; i++) {
                    uint32_t c=point(pl+first,last-first,x+i,y+j);
                    r+=c>>16&255; g+=c>>8&255; b+=c&255;
                }
            const unsigned d=SG_SCALE*SG_SCALE;
            out[oy*ow+ox]=((r+d/2)/d)<<16 | ((g+d/2)/d)<<8 | (b+d/2)/d;
        }
}

// Three separable passes. Fractional outer taps avoid visible steps when
// the user moves the slider across an integer radius.
static void box_line(uint32_t *p, int n, int step, int r, unsigned edge, uint32_t *tmp)
{
    for (int i=0; i<n; ++i) tmp[i] = p[i*step];
    unsigned d = (2*r-1)*256 + 2*edge;
    for (int i=0; i<n; ++i) {
        uint32_t red=d/2, green=d/2, blue=d/2;
        for (int k=-r; k<=r; ++k) {
            unsigned weight = k == -r || k == r ? edge : 256;
            uint32_t c = tmp[i+k < 0 ? 0 : i+k >= n ? n-1 : i+k];
            red += ((c>>16)&255)*weight;
            green += ((c>>8)&255)*weight;
            blue += (c&255)*weight;
        }
        p[i*step] = (red/d)<<16 | (green/d)<<8 | blue/d;
    }
}

void sg_blur(uint32_t *b, int w, int h, int strength)
{
    if (strength <= 0 || w <= 0 || h <= 0) return;
    if (strength > 100) strength = 100;
    uint32_t line[256];
    int size = w > h ? w : h;
    uint32_t *tmp = size <= 256 ? line : malloc((size_t)size*4);
    if (!tmp) return;
    int r = (strength*3 + 99)/100;
    unsigned edge = ((strength*3 - (r-1)*100)*256+50)/100;
    for (int pass=0; pass<3; ++pass) {
        for (int y=0; y<h; ++y) box_line(b+y*w, w, 1, r, edge, tmp);
        for (int x=0; x<w; ++x) box_line(b+x, h, w, r, edge, tmp);
    }
    if (tmp != line) free(tmp);
}

void sg_tint(uint32_t *b, int w, int h, uint32_t tint, unsigned keep, int light)
{
    if (keep > 256) keep = 256;
    uint32_t tr = (tint >> 16 & 255) * (256 - keep), tg = (tint >> 8 & 255) * (256 - keep), tb = (tint & 255) * (256 - keep);
    for (int y = 0; y < h; y++) {
        uint32_t lift = light || h < 2 ? 0 : (uint32_t)(9 * (h - 1 - y) / (h - 1));   // the dashboard's 0.035, fading down
        for (int x = 0; x < w; x++) {
            uint32_t c = b[y * w + x];
            uint32_t r = (((c >> 16 & 255) * keep + tr) >> 8) + lift, g = (((c >> 8 & 255) * keep + tg) >> 8) + lift,
                     bl = (((c & 255) * keep + tb) >> 8) + lift;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (bl > 255) bl = 255;
            // keep the panel's text readable over a bright (dark theme) or dark (light) frame:
            // the colour stays, its brightness is held to the side the text needs
            uint32_t l = (r * 77 + g * 150 + bl * 29) >> 8;
            if (!light && l > SG_LUMA_MAX) { r = r * SG_LUMA_MAX / l; g = g * SG_LUMA_MAX / l; bl = bl * SG_LUMA_MAX / l; }
            else if (light && l < SG_LUMA_MIN) {
                uint32_t k = (255 - SG_LUMA_MIN) * 256 / (255 - l);
                r = 255 - ((255 - r) * k >> 8); g = 255 - ((255 - g) * k >> 8); bl = 255 - ((255 - bl) * k >> 8);
            }
            b[y * w + x] = r << 16 | g << 8 | bl;
        }
    }
}

void sg_upscale(const uint32_t *src, int sw, int sh, int cx, int cw, uint32_t *dst, int dw, int dh, int stride)
{
    if (sw <= 0 || sh <= 0 || cw <= 0 || dw <= 0 || dh <= 0) return;
    // centre-aligned: dst pixel i samples src at cx + (i + 0.5) * cw / dw - 0.5, in 16.16
    int32_t fx0 = (int32_t)(((int64_t)cx << 16) + ((int64_t)cw << 16) / (2 * dw) - 32768), fdx = (int32_t)(((int64_t)cw << 16) / dw);
    int32_t fy0 = (int32_t)(((int64_t)sh << 16) / (2 * dh) - 32768), fdy = (int32_t)(((int64_t)sh << 16) / dh);
    for (int j = 0; j < dh; j++) {
        int32_t fy = fy0 + j * fdy;
        if (fy < 0) fy = 0;
        int y0 = fy >> 16, y1 = y0 + 1 < sh ? y0 + 1 : sh - 1;
        uint32_t wy = (uint32_t)(fy & 0xFFFF) >> 8;
        const uint32_t *r0 = src + y0 * sw, *r1 = src + y1 * sw;
        uint32_t *d = dst + (size_t)j * stride;
        for (int i = 0; i < dw; i++) {
            int32_t fx = fx0 + i * fdx;
            if (fx < 0) fx = 0;
            int x0 = fx >> 16, x1 = x0 + 1 < sw ? x0 + 1 : sw - 1;
            if (x0 >= sw) x0 = x1 = sw - 1;
            uint32_t wx = (uint32_t)(fx & 0xFFFF) >> 8;
            uint32_t a = r0[x0], b = r0[x1], c = r1[x0], e = r1[x1], o = 0;
            for (int sh8 = 0; sh8 < 24; sh8 += 8) {
                uint32_t t = ((a >> sh8 & 255) * (256 - wx) + (b >> sh8 & 255) * wx);
                uint32_t u = ((c >> sh8 & 255) * (256 - wx) + (e >> sh8 & 255) * wx);
                o |= ((t * (256 - wy) + u * wy) >> 16) << sh8;
            }
            d[i] = o;
        }
    }
}

unsigned sg_keep(int light, int dim)
{
    if (light) return SG_KEEP_LIGHT;
    if (dim <= 0) dim = 75;
    int k = 256 - (256 - SG_KEEP_DARK) * dim / 75;
    return k < 0 ? 0 : (unsigned)k;
}
static int sg_dim = 75;
void sg_set_dim(int dim) { sg_dim = dim > 0 ? dim : 75; }

// Coverage of pixel (px, py) by a w x h rounded rectangle of radius r at
// (0, 0): pinui's sd_rrect + cov_of (1 px edge), so the glass's corners
// sit exactly under the window's own pui_window_frame.
static unsigned rrect_cov(int px, int py, int w, int h, int r)
{
    float cx = w * 0.5f, cy = h * 0.5f, hw = w * 0.5f, hh = h * 0.5f, fr = (float)r;
    float qx = (px + 0.5f > cx ? px + 0.5f - cx : cx - px - 0.5f) - (hw - fr);
    float qy = (py + 0.5f > cy ? py + 0.5f - cy : cy - py - 0.5f) - (hh - fr);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, in = qx > qy ? qx : qy;
    if (in > 0) in = 0;
    float sd = (ox > 0 && oy > 0 ? __builtin_sqrtf(ox * ox + oy * oy) : ox + oy) + in - fr;
    float a = 0.5f - sd;
    return a <= 0 ? 0 : a >= 1 ? 255 : (unsigned)(a * 255.0f + 0.5f);
}

void sg_fill_window(int w, int h, int r, uint32_t argb, uint32_t *dst, int stride)
{
    if (r < 0) r = 0;
    if (2 * r > w) r = w / 2;
    if (2 * r > h) r = h / 2;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            unsigned a = (j < r || j >= h - r) && (i < r || i >= w - r) ? rrect_cov(i, j, w, h, r) * (argb >> 24) / 255 : argb >> 24;
            dst[(size_t)j * stride + i] = (argb & 0xFFFFFFu) | (uint32_t)a << 24;
        }
}

int sg_build_window(const struct sg_plane *pl, int n, int sw, int sh, int x, int y, int w, int h, int r,
                    int strength, uint32_t tint, int light, int dim, uint32_t *dst, int stride)
{
    if (!dst || w < SG_SCALE || h < SG_SCALE || sw <= 0 || sh <= 0 || stride < w) return -1;
    if (r < 0) r = 0;
    if (2 * r > w) r = w / 2;
    if (2 * r > h) r = h / 2;
    int x0 = x - SG_MARGIN * SG_SCALE, x1 = x + w + SG_MARGIN * SG_SCALE, y0 = y, y1 = y + h;
    if (x0 < 0) x0 = 0;
    if (x1 > sw) x1 = sw;
    if (y0 < 0) y0 = 0;
    if (y1 > sh) y1 = sh;
    x0 -= x0 % SG_SCALE; y0 -= y0 % SG_SCALE;
    x1 += (SG_SCALE - x1 % SG_SCALE) % SG_SCALE; y1 += (SG_SCALE - y1 % SG_SCALE) % SG_SCALE;
    int lw = (x1 - x0) / SG_SCALE, lh = (y1 - y0) / SG_SCALE;
    if (lw <= 0 || lh <= 0) return -1;
    // Foreground compositor only. All notification sizes fit in this scratch.
    static uint32_t scratch[4096];
    size_t words = (size_t)lw*lh + 2u*w;
    uint32_t *lo = words <= 4096 ? scratch : malloc(words*sizeof *lo);
    if (!lo) return -1;
    uint32_t *row = lo + (size_t)lw*lh, *col = row + w;
    sg_sample(pl, n, x0, y0, lw * SG_SCALE, lh * SG_SCALE, lo);
    sg_blur(lo, lw, lh, strength);
    sg_tint(lo, lw, lh, tint, sg_keep(light, dim), light);
    // one row at a time (dst may be uncached): bilinear from the small copy, screen-exact
    // (small pixel k covers screen x0 + 8k .. x0 + 8k + 7; centre-aligned as sg_upscale)
    for (int i = 0; i < w; i++) {           // per column: the left small pixel (<< 8) and its weight
        int32_t fx = (int32_t)((((int64_t)(x + i - x0) << 16) + 32768) / SG_SCALE) - 32768;
        if (fx < 0) fx = 0;
        int xa = fx >> 16;
        uint32_t wx = (uint32_t)(fx & 0xFFFF) >> 8;
        if (xa >= lw - 1) { xa = lw - 1; wx = 0; }
        col[i] = (uint32_t)xa << 8 | wx;
    }
    for (int j = 0; j < h; j++) {
        int32_t fy = (int32_t)((((int64_t)(y + j - y0) << 16) + 32768) / SG_SCALE) - 32768;
        if (fy < 0) fy = 0;
        int ya = fy >> 16, yb = ya + 1 < lh ? ya + 1 : lh - 1;
        if (ya >= lh) ya = yb = lh - 1;
        uint32_t wy = (uint32_t)(fy & 0xFFFF) >> 8;
        const uint32_t *ra = lo + (size_t)ya * lw, *rb = lo + (size_t)yb * lw;
        int corner = j < r || j >= h - r;
        for (int i = 0; i < w; i++) {
            int xa = (int)(col[i] >> 8), xb = xa + 1 < lw ? xa + 1 : xa;
            uint32_t wx = col[i] & 255, o = 0;
            uint32_t a = ra[xa], b = ra[xb], c = rb[xa], e = rb[xb];
            for (int s8 = 0; s8 < 24; s8 += 8) {
                uint32_t t = (a >> s8 & 255) * (256 - wx) + (b >> s8 & 255) * wx;
                uint32_t u = (c >> s8 & 255) * (256 - wx) + (e >> s8 & 255) * wx;
                o |= ((t * (256 - wy) + u * wy) >> 16) << s8;
            }
            unsigned al = corner && (i < r || i >= w - r) ? rrect_cov(i, j, w, h, r) : 255;
            row[i] = o | (uint32_t)al << 24;
        }
        memcpy(dst + (size_t)j * stride, row, (size_t)w * 4);
    }
    if (lo != scratch) free(lo);
    return 0;
}

uint32_t *sg_build_small(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
                         int *lw_out, int *lh_out, int *cx_out, sg_clock clk, uint32_t us[2])
{
    return sg_build_small_into(pl,n,px,pw,ph,strength,tint,light,lw_out,lh_out,cx_out,clk,us,0);
}

uint32_t *sg_build_small_into(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
                         int *lw_out, int *lh_out, int *cx_out, sg_clock clk, uint32_t us[2], uint32_t *reuse)
{
    if (pw <= 0 || ph <= 0 || px < 0 || pw % SG_SCALE) return 0;
    int margin = px >= SG_MARGIN * SG_SCALE ? SG_MARGIN : px / SG_SCALE;   // small pixels left of the panel
    int lw = pw / SG_SCALE + margin, lh = (ph + SG_SCALE - 1) / SG_SCALE;
    uint32_t *lo = reuse ? reuse : malloc((size_t)lw * lh * 4);
    if (!lo) return 0;
    uint64_t t0 = clk ? clk() : 0;
    sg_sample(pl, n, px - margin * SG_SCALE, 0, lw * SG_SCALE, lh * SG_SCALE, lo);
    uint64_t t1 = clk ? clk() : 0;
    sg_blur(lo, lw, lh, strength);
    sg_tint(lo, lw, lh, tint, sg_keep(light, sg_dim), light);
    uint64_t t2 = clk ? clk() : 0;
    if (us) { us[0] = (uint32_t)(t1 - t0); us[1] = (uint32_t)(t2 - t1); }
    *lw_out = lw; *lh_out = lh; *cx_out = margin;
    return lo;
}

int sg_build(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
             uint32_t *dst, sg_clock clk, uint32_t us[3])
{
    if (!dst) return -1;
    int lw, lh, margin;
    uint32_t u2[2] = { 0, 0 };
    uint32_t *lo = sg_build_small(pl, n, px, pw, ph, strength, tint, light, &lw, &lh, &margin, clk, u2);
    if (!lo) return -1;
    uint64_t t2 = clk ? clk() : 0;
    sg_upscale(lo, lw, lh, margin, pw / SG_SCALE, dst, pw, ph, pw);
    uint64_t t3 = clk ? clk() : 0;
    free(lo);
    if (us) { us[0] = u2[0]; us[1] = u2[1]; us[2] = (uint32_t)(t3 - t2); }
    return 0;
}
