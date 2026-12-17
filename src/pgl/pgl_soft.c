// pgl_soft.c - reference software rasteriser back-end for pgl.
// Same interface as pgl_v3d.c; renders into an RGBA buffer that the host
// test harness dumps as PPM (host only since the built-in Quake was retired), via
// pgl_soft_present(). Slow and simple on purpose: it is the reference the
// GPU back-end is compared with. GPL-2.0-or-later.

#include <GL/gl.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "pgl_backend.h"

static int W, H;
uint32_t *soft_color;            // RGBA8, byte 0 = R, row 0 = top
static float *depth;
static struct pgl_vtx *vbuf;
static int vused, vcap = 1 << 20;

int pglb_init(int w, int h)
{
    W = w; H = h;
    soft_color = calloc((size_t)w * h, 4);
    depth = calloc((size_t)w * h, 4);
    vbuf = malloc((size_t)vcap * sizeof *vbuf);
    return 0;
}
void pglb_begin_frame(void) { vused = 0; }
struct pgl_vtx *pglb_alloc(int n)
{
    if (vused + n > vcap) return 0;
    struct pgl_vtx *p = vbuf + vused;
    vused += n;
    return p;
}
void pglb_clear(unsigned mask, const float c[4], float d)
{
    uint32_t cc = (uint32_t)(c[0] * 255) | (uint32_t)(c[1] * 255) << 8 | (uint32_t)(c[2] * 255) << 16 | (uint32_t)(c[3] * 255) << 24;
    for (int i = 0; i < W * H; i++) {
        if (mask & GL_COLOR_BUFFER_BIT) soft_color[i] = cc;
        if (mask & GL_DEPTH_BUFFER_BIT) depth[i] = d;
    }
}
void pglb_tex_delete(struct pgl_tex *t) { (void)t; }
void pglb_tex_update(struct pgl_tex *t, int level, int x, int y, int w, int h) { (void)t; (void)level; (void)x; (void)y; (void)w; (void)h; }
void pgl_soft_present(const uint32_t *rgba, int w, int h) __attribute__((weak));
void pglb_end_frame(void) { if (pgl_soft_present) pgl_soft_present(soft_color, W, H); }
void pglb_finish(void) { }
void pglb_shutdown(void) { free(soft_color); free(depth); free(vbuf); soft_color = 0; depth = 0; vbuf = 0; }
void (*pgl_present_override)(const void *buf, int w, int h, int pitch);

static float clampf(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void sample(const struct pgl_tex *t, float s, float tt, float out[4])
{
    int w = t->w[0], h = t->h[0];
    float u = s * w - 0.5f, v = tt * h - 0.5f;
    int linear = t->mag_filter == GL_LINEAR;
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - x0, fy = v - y0;
    if (!linear) { x0 = (int)floorf(s * w); y0 = (int)floorf(tt * h); fx = fy = 0; }
    float acc[4] = { 0, 0, 0, 0 };
    for (int j = 0; j < (linear ? 2 : 1); j++)
        for (int i = 0; i < (linear ? 2 : 1); i++) {
            int x = x0 + i, y = y0 + j;
            if (t->wrap_s == GL_REPEAT) { x %= w; if (x < 0) x += w; } else x = x < 0 ? 0 : x >= w ? w - 1 : x;
            if (t->wrap_t == GL_REPEAT) { y %= h; if (y < 0) y += h; } else y = y < 0 ? 0 : y >= h ? h - 1 : y;
            uint32_t p = t->data[0][y * w + x];
            float wgt = linear ? (i ? fx : 1 - fx) * (j ? fy : 1 - fy) : 1;
            for (int k = 0; k < 4; k++) acc[k] += wgt * ((p >> (8 * k)) & 255) / 255.0f;
        }
    memcpy(out, acc, sizeof acc);
}

static float factor(int f, int ch, const float *s, const float *d)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return s[ch];
    case GL_ONE_MINUS_SRC_COLOR: return 1 - s[ch];
    case GL_SRC_ALPHA: return s[3];
    case GL_ONE_MINUS_SRC_ALPHA: return 1 - s[3];
    case GL_DST_COLOR: return d[ch];
    case GL_ONE_MINUS_DST_COLOR: return 1 - d[ch];
    case GL_DST_ALPHA: return d[3];
    case GL_ONE_MINUS_DST_ALPHA: return 1 - d[3];
    }
    return 1;
}

static int depth_pass(int f, float z, float d)
{
    switch (f) {
    case GL_NEVER: return 0;
    case GL_LESS: return z < d;
    case GL_EQUAL: return z == d;
    case GL_LEQUAL: return z <= d;
    case GL_GREATER: return z > d;
    case GL_NOTEQUAL: return z != d;
    case GL_GEQUAL: return z >= d;
    }
    return 1;
}

struct sv { float x, y, z, iw, s, t, c[4]; };

static void raster(const struct pgl_state *st, const struct pgl_vtx *tri)
{
    struct sv v[3];
    for (int i = 0; i < 3; i++) {
        const struct pgl_vtx *p = &tri[i];
        float iw = 1 / p->w;
        float nx = p->x * iw, ny = p->y * iw, nz = p->z * iw;
        v[i].x = st->vp_x + (nx + 1) * st->vp_w * 0.5f;
        v[i].y = H - (st->vp_y + (ny + 1) * st->vp_h * 0.5f);      // top-down
        v[i].z = st->depth_n + (nz + 1) * 0.5f * (st->depth_f - st->depth_n);
        v[i].iw = iw;
        v[i].s = p->s * iw; v[i].t = p->t * iw;
        v[i].c[0] = p->r * iw; v[i].c[1] = p->g * iw; v[i].c[2] = p->b * iw; v[i].c[3] = p->a * iw;
    }
    // signed area in GL window space (y up): > 0 = CCW = front
    float area = (v[1].x - v[0].x) * (v[0].y - v[2].y) - (v[2].x - v[0].x) * (v[0].y - v[1].y);
    if (area == 0) return;
    int front = area > 0;
    if (st->cull == 1 && front) return;
    if (st->cull == 2 && !front) return;
    if (st->cull == 3) return;
    float minx = fminf(v[0].x, fminf(v[1].x, v[2].x)), maxx = fmaxf(v[0].x, fmaxf(v[1].x, v[2].x));
    float miny = fminf(v[0].y, fminf(v[1].y, v[2].y)), maxy = fmaxf(v[0].y, fmaxf(v[1].y, v[2].y));
    int vx0 = st->vp_x, vx1 = st->vp_x + st->vp_w, vy0 = H - (st->vp_y + st->vp_h), vy1 = H - st->vp_y;
    int x0 = (int)fmaxf(floorf(minx), (float)(vx0 > 0 ? vx0 : 0)), x1 = (int)fminf(ceilf(maxx), (float)(vx1 < W ? vx1 : W));
    int y0 = (int)fmaxf(floorf(miny), (float)(vy0 > 0 ? vy0 : 0)), y1 = (int)fminf(ceilf(maxy), (float)(vy1 < H ? vy1 : H));
    // edge function in screen space (y down): e(a,b,p) = (b.x-a.x)(p.y-a.y) - (b.y-a.y)(p.x-a.x)
    float A = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float px = x + 0.5f, py = y + 0.5f;
            float w0 = ((v[2].x - v[1].x) * (py - v[1].y) - (v[2].y - v[1].y) * (px - v[1].x)) / A;
            float w1 = ((v[0].x - v[2].x) * (py - v[2].y) - (v[0].y - v[2].y) * (px - v[2].x)) / A;
            float w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float z = w0 * v[0].z + w1 * v[1].z + w2 * v[2].z;
            int idx = y * W + x;
            if (st->depth_test && !depth_pass(st->depth_func, z, depth[idx])) continue;
            float iw = w0 * v[0].iw + w1 * v[1].iw + w2 * v[2].iw, rw = 1 / iw;
            float col[4];
            for (int k = 0; k < 4; k++) col[k] = (w0 * v[0].c[k] + w1 * v[1].c[k] + w2 * v[2].c[k]) * rw;
            if (st->variant != PGL_V_COLOR && st->tex) {
                float tc[4];
                sample(st->tex, (w0 * v[0].s + w1 * v[1].s + w2 * v[2].s) * rw,
                       (w0 * v[0].t + w1 * v[1].t + w2 * v[2].t) * rw, tc);
                for (int k = 0; k < 4; k++) col[k] *= tc[k];
                if (st->variant == PGL_V_TEX_ATEST && col[3] <= 0.666f) continue;
            }
            for (int k = 0; k < 4; k++) col[k] = clampf(col[k]);
            uint32_t dp = soft_color[idx];
            float d[4] = { (dp & 255) / 255.0f, ((dp >> 8) & 255) / 255.0f, ((dp >> 16) & 255) / 255.0f, (dp >> 24) / 255.0f };
            float o[4];
            for (int k = 0; k < 4; k++) {
                o[k] = st->blend ? clampf(col[k] * factor(st->blend_src, k, col, d) + d[k] * factor(st->blend_dst, k, col, d)) : col[k];
                if (!(st->color_mask & (1 << k))) o[k] = d[k];
            }
            soft_color[idx] = (uint32_t)(o[0] * 255 + 0.5f) | (uint32_t)(o[1] * 255 + 0.5f) << 8 |
                              (uint32_t)(o[2] * 255 + 0.5f) << 16 | (uint32_t)(o[3] * 255 + 0.5f) << 24;
            if (st->depth_write) depth[idx] = z;
        }
}

static struct pgl_vtx lerp(const struct pgl_vtx *a, const struct pgl_vtx *b, float t)
{
    struct pgl_vtx r;
    const float *pa = &a->x, *pb = &b->x;
    float *pr = &r.x;
    for (int i = 0; i < 10; i++) pr[i] = pa[i] + (pb[i] - pa[i]) * t;
    return r;
}

void pglb_draw(const struct pgl_state *st, struct pgl_vtx *v, int n)
{
    for (int i = 0; i + 2 < n; i += 3) {
        // clip against the near plane z > -w (and w > 0)
        struct pgl_vtx in[3] = { v[i], v[i + 1], v[i + 2] }, out[4];
        int k = 0;
        for (int j = 0; j < 3; j++) {
            const struct pgl_vtx *a = &in[j], *b = &in[(j + 1) % 3];
            float da = a->z + a->w, db = b->z + b->w;
            if (da >= 0) out[k++] = *a;
            if ((da >= 0) != (db >= 0)) out[k++] = lerp(a, b, da / (da - db));
        }
        if (k < 3) continue;
        struct pgl_vtx t1[3] = { out[0], out[1], out[2] };
        raster(st, t1);
        if (k == 4) { struct pgl_vtx t2[3] = { out[0], out[2], out[3] }; raster(st, t2); }
    }
}
