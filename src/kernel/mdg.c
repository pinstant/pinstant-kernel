// mdg.c - "pgl mini": the mini-dash's frame builder (mdg.h): primitives to
// quads over two atlases, batched by atlas and clip, handed to the back end
// (mdg_be.h). Pure: host-tested with test/mdg/mdg_soft.c. GPL-2.0-or-later.
#include <string.h>
#include "mdg.h"
#include "mdg_be.h"

#ifndef MDG_BUDGET_US
#define MDG_BUDGET_US 30000u        // a frame waits this long for the GPU, then the CPU draws it
#endif
#ifndef USE_MDG
#define USE_MDG 1                   // MDG=0 ./build.sh: a kernel whose mini-dash is always drawn by the CPU (A/B checks)
#endif
#define FAIL_LIMIT 3                // consecutive failed jobs: the GPU renderer is off until reboot

static inline float sq_root(float x)       // as sysui_draw.c, so corners match the CPU's bit for bit
{
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

// ---- atlases: shelf packing, a key -> rect table; a reset forgets everything ----
struct ent { uint64_t key; uint32_t gen; int16_t x, y, w, h; };
#define MASK_SLOTS 4096
#define IMG_SLOTS  256
struct atlas {
    int W, H, border, nslots;
    struct ent *slot;
    uint32_t gen;
    int used;                       // entries this generation
    int x, y, shelf_h;              // packing cursor
};
static struct ent mask_slots[MASK_SLOTS], img_slots[IMG_SLOTS];
static struct atlas atl[MDG_NTEX] = {
    [MDG_TEX_GLASS] = { .W = MDG_GLASS_W, .H = MDG_GLASS_H },
    [MDG_TEX_MASK]  = { MDG_MASK_W, MDG_MASK_H, 0, MASK_SLOTS, mask_slots, 1, 0, 0, 0, 0 },
    [MDG_TEX_IMAGE] = { MDG_IMG_W, MDG_IMG_H, 1, IMG_SLOTS, img_slots, 1, 0, 0, 0, 0 },
};
static uint32_t rowbuf[MDG_MASK_W > MDG_IMG_W + 2 ? MDG_MASK_W : MDG_IMG_W + 2];
static int white_ok;                // the mask atlas's white block is stored (this generation)

static void atlas_reset(struct atlas *a)
{
    a->gen++;
    a->used = 0;
    a->x = a->y = a->shelf_h = 0;
    if (a == &atl[MDG_TEX_MASK]) white_ok = 0;
}

static uint64_t mix64(uint64_t h)
{
    h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33;
    return h ? h : 1;
}
static uint64_t fnv(uint64_t h, const void *p, uint32_t n)
{
    const uint8_t *b = p;
    for (uint32_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}

// Find key; else place a w x h rect (plus the border all round). 1 = found,
// 0 = placed (*fresh: upload it), -1 = no room (or table full).
static int atlas_get(struct atlas *a, uint64_t key, int w, int h, int *x, int *y)
{
    uint32_t m = (uint32_t)a->nslots - 1, i = (uint32_t)key & m;
    for (uint32_t n = 0; n < (uint32_t)a->nslots; n++, i = (i + 1) & m) {
        struct ent *e = &a->slot[i];
        if (e->gen != a->gen) break;                       // empty (this generation)
        if (e->key == key && e->w == w && e->h == h) { *x = e->x; *y = e->y; return 1; }
    }
    if (a->used * 4 >= a->nslots * 3) return -1;           // keep probing short
    int bw = w + 2 * a->border + 1, bh = h + 2 * a->border + 1;   // + 1: a gap to the neighbours
    if (bw > a->W || bh > a->H) return -1;
    if (a->x + bw > a->W) { a->y += a->shelf_h; a->x = 0; a->shelf_h = 0; }
    if (a->y + bh > a->H) return -1;
    *x = a->x + a->border; *y = a->y + a->border;
    a->x += bw;
    if (bh > a->shelf_h) a->shelf_h = bh;
    for (i = (uint32_t)key & m;; i = (i + 1) & m) {
        struct ent *e = &a->slot[i];
        if (e->gen != a->gen) { *e = (struct ent){ key, a->gen, (int16_t)*x, (int16_t)*y, (int16_t)w, (int16_t)h }; break; }
    }
    a->used++;
    return 0;
}

// ---- state ----------------------------------------------------------------------
static int ready, enabled = 1, fails;
static struct mdg_stats st;
static uint8_t scratch_mem[MDG_SCRATCH] __attribute__((aligned(16)));

int mdg_init(void)
{
    if (ready) return 0;
    if (!USE_MDG || mdgb_init(640, 1080)) return -1;
    atlas_reset(&atl[MDG_TEX_MASK]);
    atlas_reset(&atl[MDG_TEX_IMAGE]);
    ready = 1;
    return 0;
}

void mdg_set_enabled(int on) { enabled = on != 0; }
void mdg_get_stats(struct mdg_stats *s) { *s = st; }
const char *mdg_status_name(int s)
{
    switch (s) {
    case MDG_OK: return "ok";
    case MDG_OFF: return "off";
    case MDG_BUSY: return "busy";
    case MDG_TIMEOUT: return "timeout";
    case MDG_FAILED: return "failed";
    case MDG_FULL: return "full";
    }
    return "?";
}

int mdg_available(void) { return ready && enabled && fails < FAIL_LIMIT && mdgb_up() && mdgb_idle(); }

int mdg_begin(struct mdg_rec *r, int w, int h)
{
    r->status = MDG_OFF;
    if (!ready || !enabled || fails >= FAIL_LIMIT || !mdgb_up()) { st.cpu_frames++; return MDG_OFF; }
    if (!mdgb_idle()) { st.busy++; st.cpu_frames++; r->status = MDG_BUSY; return MDG_BUSY; }
    if (w <= 0 || h <= 0 || w > 640 || h > 1080) { st.cpu_frames++; return MDG_OFF; }
    r->w = w; r->h = h;
    r->clip_w = w; r->clip_h = h;
    r->v = mdgb_vertices(&r->cap);
    r->nv = 0; r->nb = 0;
    r->scratch = scratch_mem; r->scratch_used = 0;
    r->quads = r->masks_new = r->images_new = 0;
    r->status = MDG_OK;
    return MDG_OK;
}

const uint32_t *mdg_end(struct mdg_rec *r, int *status)
{
    const uint32_t *out = 0;
    int s = r->status;
    if (s == MDG_FULL) {
        st.full++;
        atlas_reset(&atl[MDG_TEX_MASK]);           // the next frame starts the atlases afresh
        atlas_reset(&atl[MDG_TEX_IMAGE]);
    } else if (s == MDG_OK) {
        uint64_t t0 = mdgb_now_us();
        s = mdgb_render(r->w, r->h, r->b, r->nb, r->nv, MDG_BUDGET_US, &out);
        uint32_t us = (uint32_t)(mdgb_now_us() - t0);
        st.last_us = us;
        if (us > st.max_us) st.max_us = us;
        if (s == MDG_OK) { st.frames++; fails = 0; }
        else if (s == MDG_TIMEOUT) st.timeouts++;
        else if (s == MDG_BUSY) st.busy++;
        else if (s == MDG_FULL) st.full++;
        else { st.failures++; fails++; s = MDG_FAILED; }
    }
    if (s != MDG_OK) { out = 0; st.cpu_frames++; }
    if (status) *status = s;
    r->status = MDG_OFF;
    return out;
}

void *mdg_scratch(struct mdg_rec *r, uint32_t bytes)
{
    bytes = (bytes + 15u) & ~15u;
    if (r->status != MDG_OK || r->scratch_used + bytes > MDG_SCRATCH) { if (r->status == MDG_OK) r->status = MDG_FULL; return 0; }
    void *p = r->scratch + r->scratch_used;
    r->scratch_used += bytes;
    memset(p, 0, bytes);
    return p;
}

// ---- quads ------------------------------------------------------------------------
void mdg_clip(struct mdg_rec *r, int w, int h) { r->clip_w = w < r->w ? w : r->w; r->clip_h = h < r->h ? h : r->h; }

static int batch_for(struct mdg_rec *r, int tex)
{
    struct mdg_batch *b = r->nb ? &r->b[r->nb - 1] : 0;
    if (b && b->tex == tex && b->cw == r->clip_w && b->ch == r->clip_h) return 1;
    if (r->nb >= MDG_MAX_BATCH) { r->status = MDG_FULL; return 0; }
    b = &r->b[r->nb++];
    *b = (struct mdg_batch){ (uint8_t)tex, 0, 0, (int16_t)r->clip_w, (int16_t)r->clip_h, r->nv, 0 };
    return 1;
}

struct col { float r, g, b, a; };
static struct col col_of(uint32_t rgb, unsigned a255)
{
    return (struct col){ (rgb >> 16 & 255) / 255.0f, (rgb >> 8 & 255) / 255.0f, (rgb & 255) / 255.0f, a255 / 255.0f };
}

// One quad: pixel rect [x0, x1) x [y0, y1), texels [s0, s1) x [t0, t1) of atlas
// tex (in texels), colour cl at x0 and cr at x1 (a horizontal gradient).
static void quad(struct mdg_rec *r, int tex, float x0, float y0, float x1, float y1,
                 float s0, float t0, float s1, float t1, struct col cl, struct col cr)
{
    if (r->status != MDG_OK || x1 <= x0 || y1 <= y0) return;
    if (x1 <= 0 || y1 <= 0 || x0 >= r->clip_w || y0 >= r->clip_h) return;   // wholly clipped
    if (r->nv + 6 > r->cap) { r->status = MDG_FULL; return; }
    if (!batch_for(r, tex)) return;
    const struct atlas *a = &atl[tex];
    float sx = 2.0f / r->w, sy = 2.0f / r->h, tu = 1.0f / a->W, tv = 1.0f / a->H;
    float X0 = x0 * sx - 1, X1 = x1 * sx - 1, Y0 = y0 * sy - 1, Y1 = y1 * sy - 1;
    float S0 = s0 * tu, S1 = s1 * tu, T0 = t0 * tv, T1 = t1 * tv;
    struct mdg_vtx c[4] = {
        { X0, Y0, 0, 1, S0, T0, cl.r, cl.g, cl.b, cl.a }, { X1, Y0, 0, 1, S1, T0, cr.r, cr.g, cr.b, cr.a },
        { X0, Y1, 0, 1, S0, T1, cl.r, cl.g, cl.b, cl.a }, { X1, Y1, 0, 1, S1, T1, cr.r, cr.g, cr.b, cr.a },
    };
    struct mdg_vtx *v = r->v + r->nv;
    v[0] = c[0]; v[1] = c[1]; v[2] = c[2];
    v[3] = c[1]; v[4] = c[3]; v[5] = c[2];
    r->nv += 6;
    r->b[r->nb - 1].count += 6;
    r->quads++;
}

void mdg_glass_quad(struct mdg_rec *r)
{
    struct col c = col_of(0xffffff, 255);
    quad(r, MDG_TEX_GLASS, 0, 0, r->w, r->h, 4, 0, MDG_GLASS_W, MDG_GLASS_H, c, c);
}

static int white(struct mdg_rec *r)
{
    if (white_ok) return 1;
    int x, y;
    if (atlas_get(&atl[MDG_TEX_MASK], 0x57417465ull /* "WhIte" */, 4, 4, &x, &y) < 0 || x || y) {
        r->status = MDG_FULL;                 // the white block must be the first thing after a reset
        return 0;
    }
    static const uint32_t w16[16] = { [0 ... 15] = 0xFFFFFFFFu };
    mdgb_tex_store(MDG_TEX_MASK, 0, 0, 4, 4, w16, 4);
    white_ok = 1;
    return 1;
}

static void solid(struct mdg_rec *r, float x0, float y0, float x1, float y1, struct col cl, struct col cr)
{
    if (!white(r)) return;
    quad(r, MDG_TEX_MASK, x0, y0, x1, y1, 2, 2, 2, 2, cl, cr);    // the white block's middle
}

void mdg_fill(struct mdg_rec *r, int x, int y, int w, int h, uint32_t rgb, unsigned a255)
{
    if (w <= 0 || h <= 0 || !a255) return;
    struct col c = col_of(rgb, a255 > 255 ? 255 : a255);
    solid(r, (float)x, (float)y, (float)(x + w), (float)(y + h), c, c);
}

// Upload a coverage mask (w x h) at (ax, ay): white, coverage in alpha.
static void store_mask(int ax, int ay, int w, int h, const uint8_t *a, int stride)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) rowbuf[i] = 0x00FFFFFFu | (uint32_t)a[j * stride + i] << 24;
        mdgb_tex_store(MDG_TEX_MASK, ax, ay + j, w, 1, rowbuf, w);
    }
}

// The top-left corner mask of radius rad, at (*x, *y) in the mask atlas.
static int corner(struct mdg_rec *r, int rad, int *x, int *y)
{
    int f = atlas_get(&atl[MDG_TEX_MASK], mix64(0xC0C0000000ull + (uint64_t)rad), rad, rad, x, y);
    if (f < 0) { r->status = MDG_FULL; return 0; }
    if (f == 0) {
        for (int j = 0; j < rad; j++) {
            for (int i = 0; i < rad; i++) rowbuf[i] = 0x00FFFFFFu | (uint32_t)mdg_corner_cov(i, j, rad, sq_root) << 24;
            mdgb_tex_store(MDG_TEX_MASK, *x, *y + j, rad, 1, rowbuf, rad);
        }
        r->masks_new++;
    }
    return 1;
}

void mdg_rrect(struct mdg_rec *r, int x, int y, int w, int h, int rad, uint32_t c0, uint32_t c1, int grad)
{
    if (w <= 0 || h <= 0 || r->status != MDG_OK) return;
    if (rad * 2 > h) rad = h / 2;
    if (rad * 2 > w) rad = w / 2;
    if (!grad) c1 = c0;
    // colour at a pixel edge X: pixel i's centre gets c0 -> c1 at i / (w - 1), as the CPU's gradient
    float k = w > 1 ? 1.0f / (float)(w - 1) : 0;
    struct col a = col_of(c0, 255), b = col_of(c1, 255);
#define AT(X) ((struct col){ a.r + (b.r - a.r) * (((X) - x - 0.5f) * k), a.g + (b.g - a.g) * (((X) - x - 0.5f) * k), \
                             a.b + (b.b - a.b) * (((X) - x - 0.5f) * k), 1.0f })
    if (!white(r)) return;                         // (first after an atlas reset: it must sit at 0,0)
    if (rad <= 0) {
        if (grad) solid(r, (float)x, (float)y, (float)(x + w), (float)(y + h), AT((float)x), AT((float)(x + w)));
        else solid(r, (float)x, (float)y, (float)(x + w), (float)(y + h), a, a);
        return;
    }
    int cx, cy;
    if (!corner(r, rad, &cx, &cy)) return;
    float X0 = (float)x, X1 = (float)(x + rad), X2 = (float)(x + w - rad), X3 = (float)(x + w);
    float Y0 = (float)y, Y1 = (float)(y + rad), Y2 = (float)(y + h - rad), Y3 = (float)(y + h);
    float s0 = (float)cx, s1 = (float)(cx + rad), t0 = (float)cy, t1 = (float)(cy + rad);
    quad(r, MDG_TEX_MASK, X0, Y0, X1, Y1, s0, t0, s1, t1, AT(X0), AT(X1));     // corners: mirrored
    quad(r, MDG_TEX_MASK, X2, Y0, X3, Y1, s1, t0, s0, t1, AT(X2), AT(X3));
    quad(r, MDG_TEX_MASK, X0, Y2, X1, Y3, s0, t1, s1, t0, AT(X0), AT(X1));
    quad(r, MDG_TEX_MASK, X2, Y2, X3, Y3, s1, t1, s0, t0, AT(X2), AT(X3));
    solid(r, X1, Y0, X2, Y1, AT(X1), AT(X2));                                  // top and bottom bands
    solid(r, X1, Y2, X2, Y3, AT(X1), AT(X2));
    solid(r, X0, Y1, X3, Y2, AT(X0), AT(X3));                                  // the middle
#undef AT
}

void mdg_mask(struct mdg_rec *r, int x, int y, int w, int h, const uint8_t *a, int stride, uint32_t rgb, int stable)
{
    if (w <= 0 || h <= 0 || r->status != MDG_OK) return;
    if (x + w <= 0 || y + h <= 0 || x >= r->clip_w || y >= r->clip_h) return;
    if (!white(r)) return;
    uint64_t key = stable ? mix64((uint64_t)(uintptr_t)a ^ (uint64_t)stride << 48)
                          : mix64(fnv(0xcbf29ce484222325ull, a, (uint32_t)(stride * (h - 1) + w)) ^ (uint64_t)stride << 52);
    int ax, ay, f = atlas_get(&atl[MDG_TEX_MASK], key, w, h, &ax, &ay);
    if (f < 0) { r->status = MDG_FULL; return; }
    if (f == 0) { store_mask(ax, ay, w, h, a, stride); r->masks_new++; }
    struct col c = col_of(rgb, 255);
    quad(r, MDG_TEX_MASK, (float)x, (float)y, (float)(x + w), (float)(y + h),
         (float)ax, (float)ay, (float)(ax + w), (float)(ay + h), c, c);
}

void mdg_image(struct mdg_rec *r, int dx, int dy, int dw, int dh, const uint32_t *px, int sw, int sh, int stride,
               float u0, float v0, float u1, float v1, int has_alpha)
{
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || r->status != MDG_OK) return;
    // The first full-panel image is a stream. mdg_begin checked GPU idle,
    // so update its one atlas allocation instead of filling the atlas with
    // old frames. Ordinary icons and pictures remain content-addressed.
    int backdrop = !has_alpha && !r->nv && !dx && !dy && dw == r->w && dh == r->h;
    uint64_t key = 0x1A6Eull ^ (uint64_t)has_alpha;
    if (!backdrop)
        for (int j = 0; j < sh; j++) key = fnv(key, px + (size_t)j * stride, (uint32_t)sw * 4);
    key = mix64(key ^ (uint64_t)sw << 40 ^ (uint64_t)sh << 20);
    int ax, ay, f = atlas_get(&atl[MDG_TEX_IMAGE], key, sw, sh, &ax, &ay);
    if (f < 0) { r->status = MDG_FULL; return; }
    if (!f || backdrop) {
        // rows -1 .. sh, each with its edge texels repeated: bilinear at the edges clamps as the CPU does
        for (int j = -1; j <= sh; j++) {
            const uint32_t *s = px + (size_t)(j < 0 ? 0 : j >= sh ? sh - 1 : j) * stride;
            for (int i = -1; i <= sw; i++) {
                uint32_t c = s[i < 0 ? 0 : i >= sw ? sw - 1 : i];
                uint32_t al = has_alpha ? c >> 24 : 255;
                rowbuf[i + 1] = (c >> 16 & 255) | (c & 0xFF00) | (c & 255) << 16 | al << 24;
            }
            mdgb_tex_store(MDG_TEX_IMAGE, ax - 1, ay + j, sw + 2, 1, rowbuf, sw + 2);
        }
        r->images_new++;
    }
    struct col c = col_of(0xFFFFFF, 255);
    quad(r, MDG_TEX_IMAGE, (float)dx, (float)dy, (float)(dx + dw), (float)(dy + dh),
         ax + u0, ay + v0, ax + u1, ay + v1, c, c);
}
