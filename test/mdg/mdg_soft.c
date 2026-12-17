// mdg_soft.c - the pgl-mini back end for host tests (mdg_be.h): a reference
// rasteriser of exactly what mdg_v3d.c hands the V3D. Vertices snap to 1/256
// pixel and edges use the top-left rule (as the V3D), pixel centres sample
// the atlases (nearest: mask, bilinear clamped: image), colour = texel x
// vertex colour, blended SRC_ALPHA / ONE_MINUS_SRC_ALPHA, scissor = the
// batch's clip. GPL-2.0-or-later.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "mdg_be.h"

static uint32_t mask_tex[MDG_MASK_W * MDG_MASK_H], img_tex[MDG_IMG_W * MDG_IMG_H];   // RGBA8, byte 0 = R
static struct mdg_vtx vbuf[1 << 16];
static uint32_t outbuf[2][640 * 1080];
static int cur, inited;
int mdg_soft_fail;                   // tests: 1 = the next render fails, 2 = it times out (left pending)
static int pending;

int mdgb_init(int w, int hmax) { (void)w; (void)hmax; inited = 1; return 0; }
int mdgb_up(void) { return inited; }
int mdgb_idle(void) { if (pending) { pending--; return 0; } return 1; }
uint64_t mdgb_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
struct mdg_vtx *mdgb_vertices(int *cap) { *cap = (int)(sizeof vbuf / sizeof vbuf[0]); return vbuf; }

void mdgb_tex_store(int tex, int x, int y, int w, int h, const uint32_t *src, int stride)
{
    uint32_t *t = tex == MDG_TEX_MASK ? mask_tex : img_tex;
    int tw = tex == MDG_TEX_MASK ? MDG_MASK_W : MDG_IMG_W, th = tex == MDG_TEX_MASK ? MDG_MASK_H : MDG_IMG_H;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if ((unsigned)(x + i) < (unsigned)tw && (unsigned)(y + j) < (unsigned)th)
                t[(y + j) * tw + x + i] = src[j * stride + i];
}

static void texel(int tex, float u, float v, float o[4])
{
    const uint32_t *t = tex == MDG_TEX_MASK ? mask_tex : img_tex;
    int tw = tex == MDG_TEX_MASK ? MDG_MASK_W : MDG_IMG_W, th = tex == MDG_TEX_MASK ? MDG_MASK_H : MDG_IMG_H;
    if (tex == MDG_TEX_MASK) {
        int x = (int)floorf(u * tw), y = (int)floorf(v * th);
        x = x < 0 ? 0 : x >= tw ? tw - 1 : x; y = y < 0 ? 0 : y >= th ? th - 1 : y;
        uint32_t p = t[y * tw + x];
        for (int k = 0; k < 4; k++) o[k] = (p >> (8 * k) & 255) / 255.0f;
        return;
    }
    float fx = u * tw - 0.5f, fy = v * th - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float ax = fx - x0, ay = fy - y0;
    for (int k = 0; k < 4; k++) o[k] = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int x = x0 + i, y = y0 + j;
            x = x < 0 ? 0 : x >= tw ? tw - 1 : x; y = y < 0 ? 0 : y >= th ? th - 1 : y;
            uint32_t p = t[y * tw + x];
            float wgt = (i ? ax : 1 - ax) * (j ? ay : 1 - ay);
            for (int k = 0; k < 4; k++) o[k] += wgt * (p >> (8 * k) & 255) / 255.0f;
        }
}

static int64_t edge(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py)
{
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}
// top-left rule (screen y down): a top edge is horizontal going right... for the
// orientation used below (area > 0), a pixel on an edge counts only on top / left edges
static int top_left(int64_t ax, int64_t ay, int64_t bx, int64_t by) { return (ay == by && bx < ax) || by < ay; }

static void tri(uint32_t *fb, int W, int H, int cw, int ch, int tex, const struct mdg_vtx *v)
{
    int64_t X[3], Y[3];
    for (int i = 0; i < 3; i++) {
        X[i] = llroundf((v[i].x + 1) * 0.5f * W * 256.0f);
        Y[i] = llroundf((v[i].y + 1) * 0.5f * H * 256.0f);
    }
    int o[3] = { 0, 1, 2 };
    int64_t area = edge(X[0], Y[0], X[1], Y[1], X[2], Y[2]);
    if (area == 0) return;
    if (area < 0) { o[1] = 2; o[2] = 1; area = -area; }
    int64_t ax = X[o[0]], ay = Y[o[0]], bx = X[o[1]], by = Y[o[1]], cx = X[o[2]], cy = Y[o[2]];
    int x0 = (int)(fminf(fminf(ax, bx), cx) / 256) - 1, x1 = (int)(fmaxf(fmaxf(ax, bx), cx) / 256) + 1;
    int y0 = (int)(fminf(fminf(ay, by), cy) / 256) - 1, y1 = (int)(fmaxf(fmaxf(ay, by), cy) / 256) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > cw - 1) x1 = cw - 1;
    if (y1 > ch - 1) y1 = ch - 1;
    const struct mdg_vtx *A = &v[o[0]], *B = &v[o[1]], *C = &v[o[2]];
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            int64_t px = (int64_t)x * 256 + 128, py = (int64_t)y * 256 + 128;
            int64_t w0 = edge(bx, by, cx, cy, px, py), w1 = edge(cx, cy, ax, ay, px, py), w2 = edge(ax, ay, bx, by, px, py);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if ((w0 == 0 && !top_left(bx, by, cx, cy)) || (w1 == 0 && !top_left(cx, cy, ax, ay)) ||
                (w2 == 0 && !top_left(ax, ay, bx, by))) continue;
            float l0 = (float)w0 / (float)area, l1 = (float)w1 / (float)area, l2 = 1 - l0 - l1;
            float u = l0 * A->s + l1 * B->s + l2 * C->s, t = l0 * A->t + l1 * B->t + l2 * C->t;
            float c[4] = { l0 * A->r + l1 * B->r + l2 * C->r, l0 * A->g + l1 * B->g + l2 * C->g,
                           l0 * A->b + l1 * B->b + l2 * C->b, l0 * A->a + l1 * B->a + l2 * C->a };
            float tx[4];
            texel(tex, u, t, tx);
            for (int k = 0; k < 4; k++) { c[k] *= tx[k]; c[k] = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k]; }
            uint32_t *p = &fb[y * W + x], d = *p;
            float dr = (d >> 16 & 255) / 255.0f, dg = (d >> 8 & 255) / 255.0f, db = (d & 255) / 255.0f, a = c[3];
            uint32_t r = (uint32_t)((c[0] * a + dr * (1 - a)) * 255 + 0.5f), g = (uint32_t)((c[1] * a + dg * (1 - a)) * 255 + 0.5f),
                     b = (uint32_t)((c[2] * a + db * (1 - a)) * 255 + 0.5f);
            *p = r << 16 | g << 8 | b;
        }
}

int mdgb_render(int W, int H, const struct mdg_batch *b, int nb, int nv, uint32_t budget_us, const uint32_t **out)
{
    (void)nv; (void)budget_us;
    *out = 0;
    if (mdg_soft_fail == 1) { mdg_soft_fail = 0; return MDG_FAILED; }
    if (mdg_soft_fail == 2) { mdg_soft_fail = 0; pending = 2; return MDG_TIMEOUT; }
    uint32_t *fb = outbuf[cur];
    memset(fb, 0, (size_t)W * H * 4);
    for (int i = 0; i < nb; i++) {
        int cw = b[i].cw < W ? b[i].cw : W, ch = b[i].ch < H ? b[i].ch : H;
        for (int k = 0; k + 2 < b[i].count; k += 3) tri(fb, W, H, cw, ch, b[i].tex, &vbuf[b[i].first + k]);
    }
    *out = fb;
    cur ^= 1;
    return MDG_OK;
}
