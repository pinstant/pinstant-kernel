// glassptr.c - the glass mouse pointer (see glassptr.h). GPL-2.0-or-later.
//
// Ported from BlobbyMouse's Renderer.cs (MIT, the user's own project):
// BuildGlass (distance field -> dome -> refraction offsets, specular, rims),
// Frost (box blur), ComposeGlass, the jelly bend (inverse map, the tip never
// moves), AddShadow and the bend spring. The arrow shape is drawn here from
// a polygon (no system cursor to copy).

#include "glassptr.h"
#include <string.h>
#include <math.h>

// The freestanding libc's sqrtf is an inline wrapper of __builtin_sqrtf; with
// math errno on, clang's slow path for a negative argument calls "sqrtf",
// which is that same wrapper, and the self-call was compiled into "b ." (a
// hang on the Pi). FSQRT directly: no errno, no library call.
#if defined(__aarch64__)
static inline float gp_sqrtf(float x) { float r; __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x)); return r; }
#define sqrtf gp_sqrtf
#endif

static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static long lroundf_(float x) { return (long)(x < 0 ? x - 0.5f : x + 0.5f); }

void gp_style_default(struct gp_style *s)
{
    s->height = 96; s->strength = 2.8f; s->bevel = 0.35f; s->frost = 0.6f; s->outline = 0.6f;
    s->tint_amount = 0.05f; s->gloss = 1; s->shadow_opacity = 0.35f; s->shadow_blur = 4; s->shadow_offset = 3;
    s->scale = 1.5f; s->bend = 1.5f;   // BlobbyMouse's default feel at TV size (its 1.0 on a ~2x larger arrow)
}

// ---- the arrow -------------------------------------------------------------
// Outline in units of the height, tip at (0, 0): left edge, notch, tail.
static const float ARROW[][2] = {
    { 0.000f, 0.000f }, { 0.000f, 0.790f }, { 0.185f, 0.625f }, { 0.300f, 0.905f },
    { 0.420f, 0.855f }, { 0.305f, 0.580f }, { 0.545f, 0.575f },
};
#define NARROW (int)(sizeof ARROW / sizeof ARROW[0])

static int inside(float x, float y, float k, float ox, float oy)
{
    int c = 0;
    for (int i = 0, j = NARROW - 1; i < NARROW; j = i++) {
        float xi = ARROW[i][0] * k + ox, yi = ARROW[i][1] * k + oy;
        float xj = ARROW[j][0] * k + ox, yj = ARROW[j][1] * k + oy;
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) c = !c;
    }
    return c;
}

// 4x4 supersampled coverage; the colour of the plain (non-glass) arrow is
// white with a dark rim, used only by the frosted-only fallback's rim tables.
static void draw_arrow(struct glassptr *g)
{
    float k = g->st.height;
    int pad = 3;
    g->hx = pad; g->hy = pad;
    g->sw = (int)(0.56f * k) + 2 * pad;
    g->sh = (int)(0.92f * k) + 2 * pad;
    memset(g->spr, 0, sizeof g->spr);
    for (int y = 0; y < g->sh; y++)
        for (int x = 0; x < g->sw; x++) {
            int c = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    c += inside(x + (sx + 0.5f) / 4, y + (sy + 0.5f) / 4, k, (float)g->hx, (float)g->hy);
            int a = c * 255 / 16;
            if (a) g->spr[y * g->sw + x] = (uint32_t)a << 24 | (uint32_t)a << 16 | (uint32_t)a << 8 | (uint32_t)a;
        }
}

// ---- glass tables (BuildGlass) ----------------------------------------------
static void build_glass(struct glassptr *g)
{
    int w = g->sw, h = g->sh, n = w * h;
    float unit = g->st.height / 32.0f * 0.75f;     // BlobbyMouse: sprite size / 32 (its arrow is ~3/4 of the cell)
    float *d = g->dist, *hgt_ = g->hgt, *hs_ = g->hs;
    const float INF = 1e6f, D2 = 1.41421f;
    for (int i = 0; i < n; i++) d[i] = (g->spr[i] >> 24) >= 128 ? INF : 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int i = y * w + x;
        if (d[i] == 0) continue;
        float v = d[i];
        v = minf(v, (x > 0 ? d[i - 1] : 0) + 1); v = minf(v, (y > 0 ? d[i - w] : 0) + 1);
        v = minf(v, (x > 0 && y > 0 ? d[i - w - 1] : 0) + D2); v = minf(v, (x < w - 1 && y > 0 ? d[i - w + 1] : 0) + D2);
        d[i] = v;
    }
    for (int y = h - 1; y >= 0; y--) for (int x = w - 1; x >= 0; x--) {
        int i = y * w + x;
        if (d[i] == 0) continue;
        float v = d[i];
        v = minf(v, (x < w - 1 ? d[i + 1] : 0) + 1); v = minf(v, (y < h - 1 ? d[i + w] : 0) + 1);
        v = minf(v, (x < w - 1 && y < h - 1 ? d[i + w + 1] : 0) + D2); v = minf(v, (x > 0 && y < h - 1 ? d[i + w - 1] : 0) + D2);
        d[i] = v;
    }
    float R = 1;
    for (int i = 0; i < n; i++) R = maxf(R, d[i]);
    R = minf(R, 12 * unit);
    R = maxf(1.5f, R * g->st.bevel);
    for (int i = 0; i < n; i++) {
        float u = 1 - minf(d[i] / R, 1);
        hgt_[i] = d[i] > 0 ? R * sqrtf(1 - u * u) : 0;
    }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float sum = 0; int c = 0;
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
            int xx = x + dx, yy = y + dy;
            if (xx >= 0 && yy >= 0 && xx < w && yy < h) { sum += hgt_[yy * w + xx]; c++; }
        }
        hs_[y * w + x] = sum / c;
    }
    float k = 3.5f * unit / 2 * g->st.strength, rim = maxf(1.0f, 0.6f * unit);
    float lx = -0.5f, ly = -0.7f, lz = 1, ll = sqrtf(lx * lx + ly * ly + lz * lz);
    float hx = lx / ll, hy = ly / ll, hz = lz / ll + 1, hl = sqrtf(hx * hx + hy * hy + hz * hz);
    hx /= hl; hy /= hl; hz /= hl;
    const float tr = 0xD8, tg = 0xF0, tb = 0xFF, ta = g->st.tint_amount, ol = g->st.outline;
    int m = 0, maxoff = 0;
    for (int i = 0; i < n && m < GP_SPR_PIX; i++) {
        if (!(g->spr[i] >> 24)) continue;
        int x = i % w, y = i / w;
        float gx = ((x < w - 1 ? hs_[i + 1] : 0) - (x > 0 ? hs_[i - 1] : 0)) / 2;
        float gy = ((y < h - 1 ? hs_[i + w] : 0) - (y > 0 ? hs_[i - w] : 0)) / 2;
        float gm = sqrtf(gx * gx + gy * gy);
        if (gm > 3) { gx *= 3 / gm; gy *= 3 / gm; }
        for (int ch = 0; ch < 3; ch++) {                  // R, G, B refract slightly differently
            float disp = k * (1 + 0.12f * ch);
            int ox = (int)lroundf_(-gx * disp), oy = (int)lroundf_(-gy * disp);
            ox = clampi(ox, -127, 127); oy = clampi(oy, -127, 127);
            g->g_off[m][ch * 2] = (int8_t)ox; g->g_off[m][ch * 2 + 1] = (int8_t)oy;
            maxoff = maxi(maxoff, maxi(ox < 0 ? -ox : ox, oy < 0 ? -oy : oy));
        }
        float nx = -gx, ny = -gy, nz = 1, nl = sqrtf(nx * nx + ny * ny + nz * nz);
        nx /= nl; ny /= nl; nz /= nl;
        float ndh = maxf(0, nx * hx + ny * hy + nz * hz);
        float gl = g->st.gloss, edge = 1 - nz;
        // gloss (TV look, 0 = BlobbyMouse's): a broader highlight, a fresnel
        // edge glow and a soft sheen from the top left, so the glass reads as
        // glass over dark, flat backgrounds too
        float t = (float)x / w * 0.7f + (float)y / h - 0.42f;          // a diagonal glint streak
        float streak = maxf(0, 1 - (t < 0 ? -t : t) / 0.07f);
        float spec = 0.85f * powf(ndh, 50) + 0.12f * powf(ndh, 6) + gl * (0.25f * powf(ndh, 12) + 1.3f * edge * edge * edge + 0.28f * streak);
        float mul = (1 - ta) * (1 - (0.35f + 0.2f * gl) * edge);
        float ar = tr * ta + 255 * spec, ag = tg * ta + 255 * spec, ab = tb * ta + 255 * spec;
        float dd = d[i];
        if (dd <= rim) { float f = 1 - 0.88f * ol; mul *= f; ar = ar * f + 8 * ol; ag = ag * f + 8 * ol; ab = ab * f + 12 * ol; }
        else if (dd <= rim * 2.2f) { float f = 1 - 0.45f * ol; mul *= f; ar = ar * f + 115 * ol; ag = ag * f + 115 * ol; ab = ab * f + 115 * ol; }
        g->g_idx[m] = (uint16_t)i;
        g->g_mul[m] = (uint16_t)(mul * 256);
        g->g_add[m][0] = (uint8_t)mini(255, (int)ar); g->g_add[m][1] = (uint8_t)mini(255, (int)ag); g->g_add[m][2] = (uint8_t)mini(255, (int)ab);
        g->g_cov[m] = (uint8_t)(g->spr[i] >> 24);
        m++;
    }
    g->ng = m;
    g->max_off = maxoff + 1;
}

static int shadow_off(const struct glassptr *g) { return (int)(g->st.shadow_offset * g->st.scale + 0.5f); }
static int shadow_rad(const struct glassptr *g) { return maxi(1, (int)(g->st.shadow_blur * g->st.scale + 0.5f)); }
static int frost_rad(const struct glassptr *g) { return (int)(g->st.frost * 2 * g->st.scale + 0.5f); }

#if !__STDC_HOSTED__                    // the kernel (freestanding), not host tests
void st_log(const char *fmt, ...);
static int gp_inits;
#define GCRUMB(...) do { if (gp_inits < 2) st_log(__VA_ARGS__); } while (0)
#else
#define GCRUMB(...) do { } while (0)
#endif

static void build_layer(struct glassptr *g);

void gp_init(struct glassptr *g, const struct gp_style *st)
{
    GCRUMB("glassptr: init: height %d bend %d", (int)st->height, (int)(st->bend * 100));
    memset(g, 0, sizeof *g);
    g->st = *st;
    if (g->st.height > 128) g->st.height = 128;
    GCRUMB("glassptr: cleared");
    draw_arrow(g);
    GCRUMB("glassptr: arrow %dx%d", g->sw, g->sh);
    // characteristic length: farthest opaque pixel from the hotspot
    g->L = 1;
    for (int y = 0; y < g->sh; y++) for (int x = 0; x < g->sw; x++)
        if ((g->spr[y * g->sw + x] >> 24) > 140)
            g->L = maxf(g->L, sqrtf((float)((x - g->hx) * (x - g->hx) + (y - g->hy) * (y - g->hy))));
    g->max_bend = 0.6f * g->L * minf(g->st.bend, 2);
    GCRUMB("glassptr: L %d max_bend %d", (int)g->L, (int)g->max_bend);
    // the frame: bend reach on all sides plus the shadow; bounded by GP_MAX_W
    int m = (int)(g->st.bend > 0 ? g->max_bend * 1.3f : 0) + 2 + shadow_off(g) + 2 * shadow_rad(g) + 2;
    while (g->sw + 2 * m > GP_MAX_W || g->sh + 2 * m > GP_MAX_W) m--;
    g->margin = m;
    g->W = g->sw + 2 * m;
    g->H = g->sh + 2 * m;
    GCRUMB("glassptr: margin %d", m);
    build_glass(g);
    g->invL2 = 1 / (g->L * g->L);
    build_layer(g);
    GCRUMB("glassptr: glass built");
#if !__STDC_HOSTED__                    // the kernel (freestanding), not host tests
    gp_inits++;
#endif
}

// ---- motion (Renderer.Step + BlobbyMouse's velocity smoothing) ---------------
void gp_step(struct glassptr *g, float x, float y, float dt)
{
    if (dt <= 0) return;
    if (dt > 0.1f) dt = 0.1f;
    if (g->have_pos) {
        float k = 1 - (float)exp(-dt / 0.03);
        g->vel_x += ((x - g->last_x) / dt - g->vel_x) * k;
        g->vel_y += ((y - g->last_y) / dt - g->vel_y) * k;
    }
    g->last_x = x; g->last_y = y; g->have_pos = 1;
    if (g->st.bend <= 0 || g->max_bend <= 0) { g->bend_x = g->bend_y = g->bend_vx = g->bend_vy = 0; return; }
    float speed = sqrtf(g->vel_x * g->vel_x + g->vel_y * g->vel_y), tx = 0, ty = 0;
    if (speed > 1) {
        float a = speed * 0.012f * g->st.bend / g->max_bend, e = (float)exp(-2 * a);
        float mag = g->max_bend * (1 - e) / (1 + e);    // tanh
        tx = -g->vel_x / speed * mag; ty = -g->vel_y / speed * mag;
    }
    const float K = 220, D = 10.5f;
    // integrate in steps of at most 4 ms (stable at low frame rates)
    for (float done = 0; done < dt - 1e-6f; ) {
        float h = minf(0.004f, dt - done);
        g->bend_vx += (K * (tx - g->bend_x) - D * g->bend_vx) * h;
        g->bend_vy += (K * (ty - g->bend_y) - D * g->bend_vy) * h;
        g->bend_x += g->bend_vx * h; g->bend_y += g->bend_vy * h;
        done += h;
    }
    float mm = sqrtf(g->bend_x * g->bend_x + g->bend_y * g->bend_y), lim = g->max_bend * 1.25f;
    if (mm > lim) { g->bend_x *= lim / mm; g->bend_y *= lim / mm; }
    if (mm < 0.2f && (g->bend_vx < 0 ? -g->bend_vx : g->bend_vx) + (g->bend_vy < 0 ? -g->bend_vy : g->bend_vy) < 3 && speed < 5)
        g->bend_x = g->bend_y = g->bend_vx = g->bend_vy = 0;
}

int gp_moving(const struct glassptr *g)
{
    return g->bend_x != 0 || g->bend_y != 0 || g->vel_x * g->vel_x + g->vel_y * g->vel_y > 25;
}

void gp_cap_rect(const struct glassptr *g, int px, int py, int *cx, int *cy, int *cw, int *ch)
{
    // only what the (unbent) glass sees: the arrow, the refraction reach and
    // the frost kernel (the bend moves the drawn body, not where it looks)
    int r = g->max_off + frost_rad(g) * 2 + 1;
    *cx = px - g->hx - r;
    *cy = py - g->hy - r;
    *cw = mini(g->sw + 2 * r, GP_CAP_MAX);
    *ch = mini(g->sh + 2 * r, GP_CAP_MAX);
}

// ---- frame -----------------------------------------------------------------
// Box blur of 16-bit alpha lines (the shadow, once at init), src -> dst.
static void box_line1(const uint16_t *a, uint16_t *o, int len, int lines, int rad, int step, int line_step)
{
    int win = rad * 2 + 1;
    for (int l = 0; l < lines; l++) {
        int b0 = l * line_step, s = 0;
        for (int k = -rad; k <= rad; k++) s += a[b0 + clampi(k, 0, len - 1) * step];
        for (int i = 0; i < len; i++) {
            o[b0 + i * step] = (uint16_t)(s / win);
            s += a[b0 + mini(len - 1, i + rad + 1) * step] - a[b0 + maxi(0, i - rad) * step];
        }
    }
}

// The layer: the glass sprite over its own soft drop shadow, in a box with
// room for the shadow (sp px on every side). Its alpha never changes (the
// arrow's coverage over the shadow's), so the shadow is blurred once here and
// each frame only recolours the glass pixels.
static void build_layer(struct glassptr *g)
{
    int off = shadow_off(g), rad = shadow_rad(g), sp = off + 2 * rad + 2;
    if (g->st.shadow_opacity <= 0) sp = 0;
    while (sp && (g->sw + 2 * sp > g->W || g->sh + 2 * sp > g->H)) sp--;
    int LW = g->sw + 2 * sp, LH = g->sh + 2 * sp;
    g->sp = sp; g->LW = LW; g->LH = LH;
    uint16_t *a = g->sh_a, *t = g->sh_t;
    for (int y = 0; y < LH; y++)
        for (int x = 0; x < LW; x++) {
            int sx = x - sp - off, sy = y - sp - off;
            a[y * LW + x] = (uint16_t)(sx >= 0 && sy >= 0 && sx < g->sw && sy < g->sh ? g->spr[sy * g->sw + sx] >> 24 : 0);
        }
    if (sp)
        for (int pass = 0; pass < 2; pass++) {
            box_line1(a, t, LW, LH, rad, 1, LW);
            box_line1(t, a, LH, LW, rad, LW, 1);
        }
    int op = (int)(g->st.shadow_opacity * 256);
    for (int y = 0; y < LH; y++)
        for (int x = 0; x < LW; x++) {
            int i = y * LW + x, sx = x - sp, sy = y - sp;
            int cov = sx >= 0 && sy >= 0 && sx < g->sw && sy < g->sh ? (int)(g->spr[sy * g->sw + sx] >> 24) : 0;
            int sa = sp ? (a[i] * op) >> 8 : 0;
            int A = cov + sa * (255 - cov) / 255;
            g->layer[i] = (uint32_t)A << 24;               // colour 0: the shadow is black
        }
    for (int j = 0; j < g->ng; j++) {
        int i = g->g_idx[j], x = i % g->sw + sp, y = i / g->sw + sp, l = y * LW + x;
        int A = (int)(g->layer[l] >> 24), cov = g->g_cov[j];
        g->g_lidx[j] = (uint16_t)l;
        g->g_k[j] = (uint32_t)(A ? cov * 65536 / A : 0);   // straight colour = c * cov / A
        g->g_pm[j] = (uint16_t)(cov * 257);              // premultiplied = c * cov / 255 (<= 65535)
    }
    g->mode = 0;
}

static float bendiness(const struct glassptr *g, float u, float v)
{
    return minf((u * u + v * v) * g->invL2, 2.25f);
}

// Bilinear sample of the (premultiplied) layer at (x, y) in 24.8 fixed
// point; two channels per 32-bit lane pair (SWAR).
static inline uint32_t lerp2(uint32_t a, uint32_t b, uint32_t f)      // f 0..256
{
    uint32_t ag = (a >> 8) & 0x00FF00FFu, rb = a & 0x00FF00FFu;
    uint32_t bg = (b >> 8) & 0x00FF00FFu, bb = b & 0x00FF00FFu;
    rb = (rb * (256 - f) + bb * f) >> 8 & 0x00FF00FFu;
    ag = (ag * (256 - f) + bg * f) & 0xFF00FF00u;
    return ag | rb;
}

static uint32_t sample(const struct glassptr *g, int xf, int yf)
{
    int LW = g->LW, LH = g->LH;
    int x0 = xf >> 8, y0 = yf >> 8;
    if (x0 < -1 || y0 < -1 || x0 >= LW || y0 >= LH) return 0;
    uint32_t fx = (uint32_t)(xf & 255), fy = (uint32_t)(yf & 255);
    uint32_t p00, p10, p01, p11;
    if (x0 >= 0 && y0 >= 0 && x0 < LW - 1 && y0 < LH - 1) {
        const uint32_t *q = &g->layer[y0 * LW + x0];
        p00 = q[0]; p10 = q[1]; p01 = q[LW]; p11 = q[LW + 1];
    } else {
#define LPX(X, Y) (((X) < 0 || (Y) < 0 || (X) >= LW || (Y) >= LH) ? 0 : g->layer[(Y) * LW + (X)])
        p00 = LPX(x0, y0); p10 = LPX(x0 + 1, y0); p01 = LPX(x0, y0 + 1); p11 = LPX(x0 + 1, y0 + 1);
#undef LPX
    }
    if ((p00 | p10 | p01 | p11) == 0) return 0;
    return lerp2(lerp2(p00, p10, fx), lerp2(p01, p11, fx), fy);
}

static uint32_t recip[256];                 // (255 << 16) / a

// Frost: two box passes per axis (~ a gaussian) of the planar background,
// unnormalised sums inside a pass pair (<= 255 * 81 for radius 4) and one
// multiply after. Only the inside is right (the capture has the margin).
// Plain loops over contiguous 16-bit rows: the compiler vectorises them.
static void frost_pass(uint16_t *p, uint16_t *t, int cw, int ch, int r)
{
    int win = 2 * r + 1, xn = cw - 2 * r;
    uint32_t mul = 65536u / (uint32_t)(win * win);
    for (int y = 0; y < ch; y++) {                   // across: p -> t (t[x] = sum p[x - r .. x + r])
        const uint16_t *s = p + y * cw;
        uint16_t *o = t + y * cw + r;
        for (int x = 0; x < xn; x++) o[x] = s[x];      // (not memcpy: the kernel's copies 2-byte aligned data a byte at a time)
        for (int k = 1; k < win; k++) {
            const uint16_t *q = s + k;
            for (int x = 0; x < xn; x++) o[x] += q[x];
        }
    }
    static uint32_t acc[GP_CAP_MAX];
    for (int y = r; y < ch - r; y++) {               // down: t -> p, normalised
        const uint16_t *q = t + (y - r) * cw;
        for (int x = 0; x < cw; x++) acc[x] = q[x];
        for (int k = 1; k < win; k++) {
            q += cw;
            for (int x = 0; x < cw; x++) acc[x] += q[x];
        }
        uint16_t *o = p + y * cw;
        for (int x = 0; x < cw; x++) o[x] = (uint16_t)((acc[x] * mul) >> 16);
    }
}

void gp_render(struct glassptr *g, const uint32_t *cap, int cw, int ch)
{
    if (!recip[1]) for (int a = 1; a < 256; a++) recip[a] = (uint32_t)((255 << 16) / a);
    int r = g->max_off + frost_rad(g) * 2 + 1;      // the capture starts r px before the sprite
    int sw = g->sw, fr = frost_rad(g);
    int bent = g->bend_x != 0 || g->bend_y != 0;
    uint64_t t0 = g->clk ? g->clk() : 0, t1 = t0;
    // 1. the background into planes, frosted
    uint16_t *R = g->pl[0], *Gp = g->pl[1], *B = g->pl[2];
    int have = cap && cw == sw + 2 * r && ch == g->sh + 2 * r;
    if (have) {
        for (int i = 0; i < cw * ch; i++) { uint32_t p = cap[i]; R[i] = (uint16_t)((p >> 16) & 255); Gp[i] = (uint16_t)((p >> 8) & 255); B[i] = (uint16_t)(p & 255); }
        if (fr >= 1)
            for (int c = 0; c < 3; c++)
                for (int pass = 0; pass < 2; pass++) frost_pass(g->pl[c], g->pl[3], cw, ch, fr);
    }
    if (g->clk) { t1 = g->clk(); g->t_us[0] += t1 - t0; t0 = t1; }
    // 2. the glass pixels: refracted (per channel), shaded, rims; straight
    //    into the flat frame, or premultiplied into the layer for the bend
    int lo = g->margin - g->sp, W = g->W;           // the layer's place in the frame
    uint32_t *F = g->frame;
    if (!bent && g->mode != 1) {                     // back to flat: clear, then the shadow
        for (int y = g->by0; y < g->by1; y++) memset(&F[y * W + g->bx0], 0, sizeof(uint32_t) * (size_t)(g->bx1 - g->bx0));
        for (int y = 0; y < g->LH; y++)
            for (int x = 0; x < g->LW; x++) F[(y + lo) * W + x + lo] = g->layer[y * g->LW + x] & 0xFF000000u;
        g->mode = 1;
        g->bx0 = lo; g->by0 = lo; g->bx1 = lo + g->LW; g->by1 = lo + g->LH;
    }
    for (int j = 0; j < g->ng; j++) {
        int i = g->g_idx[j], x = i % sw + r, y = i / sw + r, mul = g->g_mul[j];
        int cr, cg, cb;
        if (have) {
            const int8_t *o = g->g_off[j];
            cr = R[(y + o[1]) * cw + x + o[0]];
            cg = Gp[(y + o[3]) * cw + x + o[2]];
            cb = B[(y + o[5]) * cw + x + o[4]];
        } else {
            cr = 0x8C; cg = 0x94; cb = 0xA0;                // frosted-only: a neutral glass
        }
        cr = mini(255, (cr * mul >> 8) + g->g_add[j][0]);
        cg = mini(255, (cg * mul >> 8) + g->g_add[j][1]);
        cb = mini(255, (cb * mul >> 8) + g->g_add[j][2]);
        int l = g->g_lidx[j];
        uint32_t A = g->layer[l] & 0xFF000000u;
        if (bent) {
            uint32_t k = g->g_pm[j];
            g->layer[l] = A | (cr * k >> 16) << 16 | (cg * k >> 16) << 8 | (cb * k >> 16);
        } else {
            uint32_t k = g->g_k[j];
            F[(l / g->LW + lo) * W + l % g->LW + lo] = A | (uint32_t)mini(255, (int)(cr * k >> 16)) << 16 |
                                                        (uint32_t)mini(255, (int)(cg * k >> 16)) << 8 | (uint32_t)mini(255, (int)(cb * k >> 16));
        }
    }
    if (g->clk) { t1 = g->clk(); g->t_us[1] += t1 - t0; t0 = t1; }
    if (!bent) return;
    // 3. bent: inverse map (src = out - bend * s(src), two fixed-point steps)
    //    from the layer, premultiplied -> straight
    for (int y = g->by0; y < g->by1; y++) memset(&F[y * W + g->bx0], 0, sizeof(uint32_t) * (size_t)(g->bx1 - g->bx0));
    int H = g->H, ox0 = lo + g->sp + g->hx, oy0 = lo + g->sp + g->hy;   // the hotspot in the frame
    float smax = 0;
    int cx[2] = { -g->sp - g->hx, g->LW - g->sp - g->hx }, cy[2] = { -g->sp - g->hy, g->LH - g->sp - g->hy };
    for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) smax = maxf(smax, bendiness(g, (float)cx[a], (float)cy[b]));
    float dx = g->bend_x * smax, dy = g->bend_y * smax;
    int x0 = maxi(0, (int)minf(0, dx) + lo - 2), x1 = mini(W, g->LW + (int)maxf(0, dx) + lo + 3);
    int y0 = maxi(0, (int)minf(0, dy) + lo - 2), y1 = mini(H, g->LH + (int)maxf(0, dy) + lo + 3);
    float lx = (float)(g->sp + g->hx), ly = (float)(g->sp + g->hy);
    // the source position, exact every 4th pixel and linear between (the
    // field is smooth), in 24.8 fixed point
#define SRC(OX, OY, SX, SY) do { float u_ = (float)((OX) - ox0), v_ = (float)((OY) - oy0), su_ = u_, sv_ = v_;         for (int it_ = 0; it_ < 2; it_++) { float s_ = bendiness(g, su_, sv_); su_ = u_ - g->bend_x * s_; sv_ = v_ - g->bend_y * s_; }         SX = (int)((su_ + lx) * 256 + 65536.5f) - 65536; SY = (int)((sv_ + ly) * 256 + 65536.5f) - 65536; } while (0)
    for (int oy = y0; oy < y1; oy++) {
        int ax, ay;
        SRC(x0, oy, ax, ay);
        for (int ox = x0; ox < x1; ox += 4) {
            int bx_, by_, n = mini(4, x1 - ox);
            SRC(ox + 4, oy, bx_, by_);
            int sx = ax, sy = ay, dxs = (bx_ - ax) / 4, dys = (by_ - ay) / 4;
            for (int k = 0; k < n; k++, sx += dxs, sy += dys) {
                uint32_t p = sample(g, sx, sy);
                int a = (int)(p >> 24);
                if (a && a != 255) {
                    uint32_t inv = recip[a];
                    p = (uint32_t)a << 24 | (uint32_t)mini(255, (int)((((p >> 16) & 255) * inv) >> 16)) << 16 |
                        (uint32_t)mini(255, (int)((((p >> 8) & 255) * inv) >> 16)) << 8 | (uint32_t)mini(255, (int)(((p & 255) * inv) >> 16));
                }
                F[oy * W + ox + k] = p;
            }
            ax = bx_; ay = by_;
        }
    }
#undef SRC
    g->mode = 2;
    g->bx0 = x0; g->by0 = y0; g->bx1 = x1; g->by1 = y1;
    if (g->clk) g->t_us[2] += g->clk() - t0;
}
