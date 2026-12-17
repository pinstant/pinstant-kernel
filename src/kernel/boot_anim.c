/* Procedural boot animation; GPL-2.0-or-later.
 *
 * Recreates the supplied 3 s GIF (assets/boot/user-boot.gif, reference only)
 * in code at 60 fps: eight silk ribbons spiral out of a white void, the
 * background drops to black while they turn into pink flames and collapse
 * into a white-hot core, orbit rings swoosh round the brand bolt as it draws
 * and fills, and a spark burst settles around it. Every frame is a pure
 * function of its index, so late frames are skipped without drift.
 *
 * Cost: ribbons drawn in polar space across their own spans only, one
 * integer pass over the 960x540 internal buffer (radius/angle per pixel come
 * from tables made once; anything that varies with radius is a per-frame
 * table of 368 entries), a few thousand particle splats, then a 2x upscale
 * into the 1080p back buffer. No libm: own sine/atan2.
 */
#include "boot_anim.h"
#include "boot_bolt.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define IW BOOT_ANIM_W
#define IH BOOT_ANIM_H
#define S 1.5f                  /* internal pixels per GIF pixel */
#define CX 480.0f               /* ribbon / glow centre (GIF 320,180) */
#define CY 270.0f
#define NQ 368                  /* rings of 1 GIF px: radius 0..367 */
#define NARM 16                 /* 8 silk ribbons + 8 sheer veils between them */
#define PI 3.14159265f
#define TAU 6.28318531f

static unsigned *px;            /* internal XRGB frame */
static uint16_t *lut_q;         /* ring (GIF px radius) per pixel */
static uint16_t *lut_a;         /* angle per pixel, 65536 per turn */
/* Ribbons are drawn in polar space, one row per GIF px of radius and ~1 GIF
 * px per cell around it, only across each ribbon's own span (cost follows
 * coverage, not area); the screen pass then just looks cells up. */
#define NP NQ
static unsigned qoff[NP + 1], qn[NP];
static uint32_t *pol;           /* premultiplied A<<24|R<<16|G<<8|B */

/* per-frame radial tables (index = ring) */
static float base_u[NQ];
static float wv[NARM][NQ], hwu[NARM][NQ], al[NARM][NQ], cr[NARM][NQ], cg[NARM][NQ], cb[NARM][NQ];
static int gr[NQ], gg[NQ], gb[NQ];      /* glow, 8.8 fixed point */
static int ray[1024];                   /* ray gain, 8.8 */
static void profile_init(void);

static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static float ffloor(float x) { float i = (float)(int)x; return i > x ? i - 1 : i; }
static float sstep(float a, float b, float x) { x = clampf((x - a) / (b - a), 0, 1); return x * x * (3 - 2 * x); }
static float lin(float a, float b, float x) { return clampf((x - a) / (b - a), 0, 1); }
static float fsin(float x)
{
    float u = x * (1 / TAU);
    u -= ffloor(u + 0.5f);                       /* [-0.5, 0.5) */
    float y = 8 * u - 16 * u * __builtin_fabsf(u); /* parabola */
    return 0.225f * (y * __builtin_fabsf(y) - y) + y;
}
static float fcos(float x) { return fsin(x + PI / 2); }
static float fatan2(float y, float x)
{
    float ax = __builtin_fabsf(x), ay = __builtin_fabsf(y);
    float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
    if (mx == 0) return 0;
    float a = mn / mx, s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = PI / 2 - r;
    if (x < 0) r = PI - r;
    return y < 0 ? -r : r;
}
static uint32_t hash(uint32_t x)
{
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return x;
}
static float rnd(uint32_t i, uint32_t salt) { return (hash(i * 0x9e3779b9u + salt) >> 8) * (1.0f / 16777216.0f); }

/* Piecewise-linear key tables over time (seconds), smoothstepped between. */
struct key { float t, v; };
static float keyed(const struct key *k, int n, float t)
{
    if (t <= k[0].t) return k[0].v;
    for (int i = 1; i < n; i++)
        if (t <= k[i].t) { float f = (t - k[i - 1].t) / (k[i].t - k[i - 1].t); f = f * f * (3 - 2 * f); return k[i - 1].v + (k[i].v - k[i - 1].v) * f; }
    return k[n - 1].v;
}
#define KEYED(arr, t) keyed(arr, (int)(sizeof arr / sizeof arr[0]), t)

/* Idle loop after the 3 s timeline (until the app's first frame): every
 * motion continues from the last timeline frame with matching value and
 * speed, so there is no jump at 3 s. Glow breathes (period 2.4 s, starting
 * at rest), sparks ease to a halt radially and begin to orbit, embers keep
 * drifting (wrapping), and one faint ring fades in and circles. */
static float idle_s(float t) { return t > 3 ? t - 3 : 0; }
static float breathe(float t) { return 1 + 0.1f * (1 - fcos(idle_s(t) * (TAU / 2.4f))); }

/* Measured from the GIF: corner grey of each 100 ms frame. */
static const struct key k_bg[] = {
    {0.05f, 253}, {0.85f, 249}, {0.95f, 232}, {1.05f, 216}, {1.15f, 187}, {1.25f, 171},
    {1.35f, 140}, {1.45f, 119}, {1.55f, 104}, {1.65f, 78}, {1.75f, 64}, {1.85f, 36},
    {1.95f, 20}, {2.05f, 16}, {2.15f, 7}};
static const struct key k_op[]   = {{0.08f, 0}, {0.25f, 0.55f}, {0.6f, 1.0f}, {1.85f, 1.0f}, {2.15f, 0.75f}, {2.4f, 0}};
static const struct key k_len[]  = {{0.08f, 0}, {0.2f, 55}, {0.3f, 110}, {0.45f, 260}, {0.7f, 420}, {1.6f, 420}, {2.0f, 250}, {2.35f, 70}};
static const struct key k_core[] = {{1.2f, 0}, {1.6f, 0.5f}, {2.0f, 1.3f}, {2.2f, 1.7f}, {2.45f, 0.4f}, {2.7f, 0.12f}, {3.0f, 0.08f}};
static const struct key k_halo[] = {{1.4f, 0}, {2.0f, 0.4f}, {2.3f, 0.55f}, {2.6f, 0.25f}, {3.0f, 0.18f}};
static const struct key k_rays[] = {{1.8f, 0}, {2.3f, 0.6f}, {3.0f, 0.3f}};
static const struct key k_edge[] = {{1.85f, 0}, {2.0f, 1}, {2.3f, 1}, {2.6f, 0.3f}};
static const struct key k_fill[] = {{2.05f, 0}, {2.25f, 0.45f}, {2.5f, 1}};
static const struct key k_bglow[] = {{2.0f, 0}, {2.4f, 1}, {3.0f, 0.85f}};

int boot_anim_init(void)
{
    if (px) return 0;
    unsigned cells = 0;
    for (int q = 0; q < NP; q++) {
        unsigned n = (unsigned)(TAU * (q + 0.5f) + 0.5f);
        qn[q] = n < 16 ? 16 : n; qoff[q] = cells; cells += qn[q];
    }
    qoff[NP] = cells;
    px = malloc((size_t)IW * IH * 4);
    lut_q = malloc((size_t)IW * IH * 2);
    lut_a = malloc((size_t)IW * IH * 2);
    pol = malloc((size_t)cells * 4);
    if (!px || !lut_q || !lut_a || !pol) { boot_anim_free(); return -1; }
    profile_init();
    for (unsigned y = 0; y < IH; y++)
        for (unsigned x = 0; x < IW; x++) {
            float dx = x + 0.5f - CX, dy = y + 0.5f - CY;
            float r = __builtin_sqrtf(dx * dx + dy * dy) * (1 / S);
            float a = fatan2(dy, dx);
            if (a < 0) a += TAU;
            unsigned q = (unsigned)r;
            lut_q[y * IW + x] = (uint16_t)(q >= NQ ? NQ - 1 : q);
            lut_a[y * IW + x] = (uint16_t)((unsigned)(a * (65536 / TAU)) & 0xffff);
        }
    return 0;
}
void boot_anim_free(void)
{
    free(px); free(lut_q); free(lut_a); free(pol);
    px = 0; lut_q = lut_a = 0; pol = 0;
}

/* Additive splat with bilinear weights (internal pixels). */
static void splat(float x, float y, float r, float g, float b)
{
    int ix = (int)ffloor(x), iy = (int)ffloor(y);
    float fx = x - ix, fy = y - iy;
    float w[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    for (int j = 0; j < 4; j++) {
        int xx = ix + (j & 1), yy = iy + (j >> 1);
        if ((unsigned)xx >= IW || (unsigned)yy >= IH) continue;
        unsigned p = px[yy * IW + xx];
        int pr = (int)((p >> 16) & 255) + (int)(r * w[j]);
        int pg = (int)((p >> 8) & 255) + (int)(g * w[j]);
        int pb = (int)(p & 255) + (int)(b * w[j]);
        px[yy * IW + xx] = (unsigned)((pr > 255 ? 255 : pr) << 16 | (pg > 255 ? 255 : pg) << 8 | (pb > 255 ? 255 : pb));
    }
}

/* Ribbon shape and colour per polar row; returns the outermost row drawn. */
static int ribbon_tables(float t)
{
    float op = KEYED(k_op, t), len = KEYED(k_len, t);
    if (op <= 0 || len <= 0) return -1;
    float dark = 1 - KEYED(k_bg, t) / 253;
    float curl = (0.12f + 0.2f * t) * (1 - 0.7f * dark), rot = -0.3f * t;
    float wa = 0.2f + 0.07f * t, wb = 0.05f + 0.04f * t, wc = 0.09f * dark;
    float grow = 0.75f + 0.25f * clampf(t, 0, 1);
    /* The opening (to ~0.9 s) is abstract and organic: each ribbon has its
     * own breathing scale and length, and bulges travel out along it, all
     * out of phase. It settles to the plain silk by 1.0 s, so the flames and
     * everything after are unchanged. */
    float ab = 1 - sstep(0.7f, 1.0f, t);
    float sc[NARM], lk[NARM], pa[NARM];
    for (int k = 0; k < NARM; k++) {
        sc[k] = 1 + ab * 0.22f * fsin(2.7f * t + k * 1.3f);            /* overall scale */
        lk[k] = len * (1 + ab * 0.3f * fsin(4.1f * t + k * 2.3f));     /* own length */
        pa[k] = ab * (0.65f + 0.35f * fsin(3.3f * t + k * 0.9f));      /* bulge strength */
    }
    int qmax = (int)(len * (1 + 0.3f * ab)) + 1;
    if (qmax >= NP) qmax = NP - 1;
    for (int q = 0; q <= qmax; q++) {
        float rg = q + 0.5f, re = rg;
        base_u[q] = rot + curl * re / 100;
        float hole = sstep(6, 45, re);
        float circ = rg * (TAU / 8);            /* GIF px per arm unit */
        for (int k = 0; k < NARM; k++) {
            int veil = k >= 8, kk = k & 7;
            float ph = kk * 1.9f + veil * 0.8f;
            float tip = clampf((lk[k] - re) / (0.4f * lk[k] + 1), 0, 1);
            float rs = re / sc[k];
            wv[k][q] = (veil ? 0.5f : 0) + wa * fsin(re / 48 - 3.2f * t + ph) + wb * fsin(re / 23 + 2.1f * t + kk * 0.7f)
                     + wc * fsin(re / 15 - 7 * t + ph * 2.3f);   /* flame flicker once dark */
            float tw = __builtin_fabsf(fcos(rs / 38 - 2.4f * t + kk * 1.3f + veil));
            /* travelling bulges and thins (outwards), strongest at the start */
            float pulse = 1 + pa[k] * (0.85f * fsin(rs / 20 - 8.5f * t + kk * 1.7f + veil * 2.1f)
                                       + 0.35f * fsin(rs / 9 - 13 * t + kk * 0.6f));
            if (pulse < 0.15f) pulse = 0.15f;
            float hw = (veil ? 6 + rs * 0.12f : 4 + rs * 0.1f) * (0.2f + 0.8f * tw) * grow * sc[k] * pulse;
            hwu[k][q] = hw / circ;
            float sheen = 1 - tw; sheen = sheen * sheen * sheen;
            al[k][q] = op * tip * hole * (veil ? 0.12f + 0.08f * sheen : 0.65f + 0.35f * sheen);
            /* silk: pink / violet arms; flames: hot pink as it darkens */
            int violet = (kk & 1) ^ veil;
            float r0 = violet ? 118 : 236, g0 = violet ? 48 : 40, b0 = violet ? 200 : 140;
            float fr = r0 + (255 - r0) * dark, fg = g0 + (62 - g0) * dark, fb = b0 + (165 - b0) * dark;
            float sh = sheen * (0.65f + 0.35f * dark);
            cr[k][q] = fr + (255 - fr) * sh;
            cg[k][q] = fg + (170 - fg) * sh;
            cb[k][q] = fb + (225 - fb) * sh;
        }
    }
    return qmax;
}

/* Cross-section of a ribbon by |distance| / half-width (0..2.6, 32 steps
 * per half-width): coverage and the bright rim of the silk, both 0..256. */
#define PROF_N 84
static uint16_t prof_a[PROF_N], prof_rim[PROF_N];
static void profile_init(void)
{
    for (int i = 0; i < PROF_N; i++) {
        float d = (i + 0.5f) / 32, v = 1 - d * (1 / 2.6f);
        float a = (d < 1 ? 1 - d * d : 0) + 0.3f * (v > 0 ? v * v : 0);
        float rim = 1 - __builtin_fabsf(d - 0.85f) * 6;
        prof_a[i] = (uint16_t)(a * 256);
        prof_rim[i] = (uint16_t)(rim > 0 ? rim * 0.55f * 256 : 0);
    }
}

/* Draw each ribbon's span into its row, premultiplied "over". */
static void ribbon_polar(int qmax, unsigned part, unsigned parts)
{
    for (int q = (int)part; q <= qmax; q += (int)parts) {
        int n = (int)qn[q];
        uint32_t *P = pol + qoff[q];
        memset(P, 0, (size_t)n * 4);
        float cpu = n * 0.125f;                 /* cells per arm unit */
        for (int k = NARM - 1; k >= 0; k--) {   /* veils first, silk on top */
            float a0 = al[k][q];
            if (a0 < 0.004f) continue;
            float uc = (k & 7) + base_u[q] + wv[k][q], hw = hwu[k][q];
            float ext = 2.6f * hw; if (ext > 3.5f) ext = 3.5f;
            int j0 = (int)ffloor((uc - ext) * cpu), j1 = (int)ffloor((uc + ext) * cpu) + 1;
            float inv = 1 / hw, step = 1 / cpu;
            float d0 = ((j0 + 0.5f) * step - uc) * inv, dd = step * inv;
            int jw = j0 % n; if (jw < 0) jw += n;
            int r = (int)cr[k][q], g = (int)cg[k][q], b = (int)cb[k][q];
            int ia0 = (int)(a0 * 256);
            /* distance in 1/32 half-widths, 16.16 fixed point */
            int32_t dq = (int32_t)(d0 * 32 * 65536), ddq = (int32_t)(dd * 32 * 65536);
            for (int j = j0; j <= j1; j++, dq += ddq, jw = jw + 1 == n ? 0 : jw + 1) {
                int di = (dq < 0 ? -dq : dq) >> 16;
                if (di >= PROF_N) continue;
                int ia = prof_a[di] * ia0 >> 8;
                if (ia <= 0) continue;
                if (ia > 255) ia = 255;
                int rim = prof_rim[di];
                int sr = (r + ((255 - r) * rim >> 8)) * ia >> 8;
                int sg = (g + ((235 - g) * rim >> 8)) * ia >> 8;
                int sb = (b + ((245 - b) * rim >> 8)) * ia >> 8;
                uint32_t p = P[jw]; int keep = 256 - ia;
                int pa = ((int)(p >> 24) * keep >> 8) + ia;
                int pr = ((int)((p >> 16) & 255) * keep >> 8) + sr;
                int pg = ((int)((p >> 8) & 255) * keep >> 8) + sg;
                int pb = ((int)(p & 255) * keep >> 8) + sb;
                P[jw] = (uint32_t)(pa > 255 ? 255 : pa) << 24 | (uint32_t)(pr > 255 ? 255 : pr) << 16 |
                        (uint32_t)(pg > 255 ? 255 : pg) << 8 | (uint32_t)(pb > 255 ? 255 : pb);
            }
        }
    }
}

/* Centre core + halo per ring, angular rays; returns the last ring that glows. */
static int glow_tables(float t)
{
    float ca = KEYED(k_core, t), ha = KEYED(k_halo, t) * breathe(t), ra = KEYED(k_rays, t);
    if (ca <= 0 && ha <= 0) return -1;
    float rc = 22 + 30 * lin(1.4f, 2.2f, t), rh = 55;
    int last = -1;
    for (int q = 0; q < NQ; q++) {
        float rg = q + 0.5f;
        float c = rg / rc; c = 1 / (1 + c * c); c *= c;
        float h = rg / rh; h = 1 / (1 + h * h);
        /* minus a floor, so the far tail ends at zero (cheap) without an edge */
        float fr = ca * c * 255 + ha * h * 255 - 4, f = fr > 0 ? fr / (fr + 4) : 0;
        gr[q] = (int)(fr * 256 > 0 ? fr * 256 : 0);
        gg[q] = (int)(f * (ca * c * 215 + ha * h * 50) * 256);
        gb[q] = (int)(f * (ca * c * 240 + ha * h * 150) * 256);
        if (gr[q] > 0) last = q;
    }
    for (int i = 0; i < 1024; i++) {
        float a = i * (TAU / 1024) + 0.05f * t;
        float m = 0.5f * fsin(13 * a + 0.3f) + 0.35f * fsin(29 * a + 1.1f) + 0.15f * fsin(7 * a + 2.0f);
        ray[i] = (int)((1 + ra * m) * 256);
    }
    return last;
}

static void bolt(float t)
{
    float eb = KEYED(k_edge, t), f = KEYED(k_fill, t), gl = KEYED(k_bglow, t) * breathe(t);
    if (eb <= 0 && f <= 0 && gl <= 0) return;
    float w = sstep(2.25f, 2.55f, t);
    int fr = 255, fg = (int)(120 + 130 * w), fbc = (int)(200 + 52 * w);
    int ia = (int)(f * 256), ie = (int)(eb * 255), ig = (int)(gl * 256);
    for (int j = 0; j < BOLT_H; j++) {
        int y = BOLT_Y + j;
        if ((unsigned)y >= IH) continue;
        for (int i = 0; i < BOLT_W; i++) {
            int x = BOLT_X + i;
            if ((unsigned)x >= IW) continue;
            int o = j * BOLT_W + i;
            int g = bolt_glow[o] * ig >> 8, c = bolt_cover[o] * ia >> 8, e = bolt_edge[o] * ie >> 8;
            if (!g && !c && !e) continue;
            unsigned p = px[y * IW + x];
            int r = (p >> 16) & 255, gg2 = (p >> 8) & 255, b = p & 255;
            r += g; gg2 += g * 60 >> 8; b += g * 170 >> 8;
            if (r > 255) r = 255;
            if (gg2 > 255) gg2 = 255;
            if (b > 255) b = 255;
            r += (fr - r) * c >> 8; gg2 += (fg - gg2) * c >> 8; b += (fbc - b) * c >> 8;
            r += e; gg2 += e * 200 >> 8; b += e * 230 >> 8;
            px[y * IW + x] = (unsigned)((r > 255 ? 255 : r) << 16 | (gg2 > 255 ? 255 : gg2) << 8 | (b > 255 ? 255 : b));
        }
    }
}

static void rings(float t)
{
    if (t > 3) {                        /* idle: one faint ring circling */
        float e = t - 3, fade = lin(0, 1.2f, e) * 0.5f;
        float a = 140 * S, b = 40 * S, tl = -0.32f + 0.25f * (2.85f - 1.85f) + 0.05f * e;
        float head = 1.6f * e, tail = 3.6f, ct = fcos(tl), st = fsin(tl);
        for (int i = 0; i < 600; i++) {
            float back = i * (tail / 600), ph = head - back, k = 1 - back / tail;
            float ex = a * fcos(ph), ey = b * fsin(ph);
            float v = fade * k * k * 300;
            splat(CX + 7 + ex * ct - ey * st, CY + ex * st + ey * ct, v, v * 0.78f, v * 0.9f);
        }
        return;
    }
    if (t < 1.85f || t > 2.85f) return;
    float fade = lin(1.85f, 1.95f, t) * (1 - lin(2.45f, 2.85f, t));
    static const float ring[3][5] = {   /* a, b (GIF px), tilt, speed, start angle */
        {140, 40, -0.32f, 7.5f, 0.0f}, {128, 34, 0.40f, -6.8f, 2.0f}, {105, 28, -0.75f, 8.4f, 4.1f}};
    for (int n = 0; n < 3; n++) {
        float a = ring[n][0] * S, b = ring[n][1] * S, tl = ring[n][2] + 0.25f * (t - 1.85f);
        float head = ring[n][4] + ring[n][3] * (t - 1.85f), tail = 4.2f;
        float ct = fcos(tl), st = fsin(tl), dir = ring[n][3] > 0 ? 1.0f : -1.0f;
        for (int i = 0; i < 700; i++) {
            float back = i * (tail / 700);
            float ph = head - dir * back, k = 1 - back / tail;
            float ex = a * fcos(ph), ey = b * fsin(ph);
            float x = CX + 7 + ex * ct - ey * st, y = CY + ex * st + ey * ct;
            float v = fade * k * k * 300;
            splat(x, y, v, v * 0.78f, v * 0.9f);
            splat(x - st * 0.8f, y + ct * 0.8f, v * 0.5f, v * 0.25f, v * 0.4f);   /* pink inner edge */
        }
    }
}

static void sparks(float t)
{
    /* the settling burst around the bolt */
    if (t >= 2.0f)
        for (uint32_t i = 0; i < 2200; i++) {
            float tb = 2.0f + 0.3f * rnd(i, 1);
            if (t < tb) continue;
            float age = t - tb, a = TAU * rnd(i, 2);
            if (t > 3) {
                /* idle: radial speed eases to zero (same speed at 3 s), and
                 * an orbit starts from rest */
                float e = t - 3, tau = 0.6f;
                age = 3 - tb + tau * (1 - 1 / (1 + e / tau));
                a += (0.25f + 0.2f * rnd(i, 8)) * e * e / (1 + e);
            }
            float r0 = (28 + 75 * rnd(i, 3)) * S, v = (12 + 40 * rnd(i, 4)) * S;
            float rr = r0 * (0.55f + 0.45f * sstep(0, 0.3f, age)) + v * age;
            float ca = fcos(a), sa = fsin(a);
            float bri = (0.4f + 0.6f * rnd(i, 5)) * lin(0, 0.08f, age) * (0.65f + 0.35f * fsin(rnd(i, 6) * 40 + t * 23)) * breathe(t);
            float white = rnd(i, 7) > 0.88f ? 1.0f : 0.0f;
            float cr0 = 520 * bri, cg0 = (130 + 320 * white) * bri, cb0 = (300 + 150 * white) * bri;
            splat(CX + 7 + ca * rr, CY + sa * rr, cr0, cg0, cb0);
            splat(CX + 7 + ca * (rr + 2), CY + sa * (rr + 2), cr0 * 0.6f, cg0 * 0.6f, cb0 * 0.6f);
        }
    /* drifting embers across the frame */
    if (t >= 1.4f)
        for (uint32_t i = 0; i < 90; i++) {
            float x = rnd(i, 11) * IW, y = rnd(i, 12) * IH;
            float dx = x - CX, dy = y - CY;
            float d = 0.08f * (t - 1.4f);
            x += dx * d; y += dy * d - 12 * (t - 1.4f);
            x -= IW * ffloor(x * (1.0f / IW)); y -= IH * ffloor(y * (1.0f / IH));   /* idle: wrap */
            float bri = lin(1.4f, 1.7f, t) * (0.4f + 0.6f * rnd(i, 13)) * (0.6f + 0.4f * fsin(rnd(i, 14) * 30 + t * 9));
            if (rnd(i, 15) < 0.35f) { float v = 260 * bri; splat(x, y, v, v * 0.45f, v * 0.2f); splat(x + 1, y, v * 0.5f, v * 0.22f, v * 0.1f); }
            else { float v = 220 * bri; splat(x, y, v, v * 0.7f, v * 0.85f); }
        }
}

/* Per-frame state shared by the phases (written by prepare only). */
static struct {
    float t;
    int qr, qg, qmax, occ, boost, iR, iG, iB;
    unsigned bgpx;
} fs;

void boot_anim_prepare(unsigned frame)
{
    if (!px) return;
    float t = frame * (1.0f / BOOT_ANIM_FPS);
    float bgl = KEYED(k_bg, t);
    float dk = 1 - bgl / 253;
    /* greys to the GIF's near-black purple (7,4,5) at the end */
    float tint = lin(30, 7, bgl);
    fs.t = t;
    fs.iR = (int)bgl; fs.iG = (int)(bgl - 3 * tint); fs.iB = (int)(bgl - 2 * tint);
    fs.bgpx = (unsigned)fs.iR << 16 | (unsigned)fs.iG << 8 | (unsigned)fs.iB;
    fs.occ = (int)((1 - 0.6f * dk) * 256); fs.boost = (int)((1 + 0.8f * dk) * 256);
    fs.qr = ribbon_tables(t);
    fs.qg = glow_tables(t);
    fs.qmax = fs.qr > fs.qg ? fs.qr : fs.qg;
}

void boot_anim_polar(unsigned part, unsigned parts)
{
    if (px && fs.qr >= 0) ribbon_polar(fs.qr, part, parts);
}

/* Runs on helper cores too: touches only this module's buffers. */
void boot_anim_band(unsigned part, unsigned parts)
{
    if (!px) return;
    unsigned y0 = IH * part / parts, y1 = IH * (part + 1) / parts;
    const int qr = fs.qr, qg = fs.qg, qmax = fs.qmax, occ = fs.occ, boost = fs.boost;
    const int iR = fs.iR, iG = fs.iG, iB = fs.iB;
    const unsigned bgpx = fs.bgpx;
    for (unsigned y = y0; y < y1; y++) {
        unsigned *row = px + y * IW;
        const uint16_t *lq = lut_q + y * IW, *la = lut_a + y * IW;
        for (unsigned x = 0; x < IW; x++) {
            int q = lq[x];
            if (q > qmax) { row[x] = bgpx; continue; }
            unsigned th = la[x];
            int r = iR << 8, g = iG << 8, b = iB << 8;
            int pq = q;
            if (pq <= qr) {
                uint32_t p = pol[qoff[pq] + ((th * qn[pq]) >> 16)];
                if (p) {
                    int m = 256 - ((int)(p >> 24) * occ >> 8);
                    r = iR * m + (int)((p >> 16) & 255) * boost;
                    g = iG * m + (int)((p >> 8) & 255) * boost;
                    b = iB * m + (int)(p & 255) * boost;
                }
            }
            if (q <= qg) {
                int rf = ray[th >> 6];
                r += gr[q] * rf >> 8; g += gg[q] * rf >> 8; b += gb[q] * rf >> 8;
            }
            r >>= 8; g >>= 8; b >>= 8;
            r = r < 0 ? 0 : r > 255 ? 255 : r;
            g = g < 0 ? 0 : g > 255 ? 255 : g;
            b = b < 0 ? 0 : b > 255 ? 255 : b;
            row[x] = (unsigned)(r << 16 | g << 8 | b);
        }
    }
}

void boot_anim_fade(int keep)
{
    if (!px || keep >= 256) return;
    if (keep < 0) keep = 0;
    for (unsigned i = 0; i < IW * IH; i++) {
        unsigned p = px[i];
        px[i] = ((((p & 0xff00ffu) * (unsigned)keep) >> 8) & 0xff00ffu) | ((((p & 0x00ff00u) * (unsigned)keep) >> 8) & 0x00ff00u);
    }
}

void boot_anim_overlay(void)
{
    if (!px) return;
    sparks(fs.t);
    rings(fs.t);
    bolt(fs.t);
}

void boot_anim_render(unsigned frame)
{
    boot_anim_prepare(frame);
    boot_anim_polar(0, 1);
    boot_anim_band(0, 1);
    boot_anim_overlay();
}

static inline unsigned avg2(unsigned a, unsigned b) { return ((a & 0xfefefe) >> 1) + ((b & 0xfefefe) >> 1); }

void boot_anim_fit(unsigned w, unsigned h, int *ox, int *oy, int *ow, int *oh)
{
    unsigned fw = w, fh = (unsigned)((uint64_t)w * IH / IW);
    if (fh > h) { fh = h; fw = (unsigned)((uint64_t)h * IW / IH); }
    *ox = (int)((w - fw) / 2); *oy = (int)((h - fh) / 2); *ow = (int)fw; *oh = (int)fh;
}

/* Runs on helper cores too. Part of parts of the output rows. */
void boot_anim_blit_part(unsigned char *dst, unsigned w, unsigned h, unsigned pitch,
                         unsigned part, unsigned parts)
{
    int ox, oy, ow, oh;
    boot_anim_fit(w, h, &ox, &oy, &ow, &oh);
    unsigned x0 = (unsigned)ox, y0 = (unsigned)oy, fw = (unsigned)ow, fh = (unsigned)oh;
    if (!px || !fw || !fh) return;
    if (fw == 2 * IW && fh == 2 * IH && !x0 && !y0) {
        /* 1080p: 2x with averaged in-between pixels and rows */
        for (unsigned y = IH * part / parts; y < IH * (part + 1) / parts; y++) {
            const unsigned *s = px + y * IW, *s2 = px + (y + 1 < IH ? y + 1 : y) * IW;
            unsigned *d0 = (unsigned *)(dst + (size_t)(2 * y) * pitch);
            unsigned *d1 = (unsigned *)(dst + (size_t)(2 * y + 1) * pitch);
            for (unsigned x = 0; x < IW; x++) {
                unsigned a = s[x], b = s[x + 1 < IW ? x + 1 : x];
                unsigned c = s2[x], d = s2[x + 1 < IW ? x + 1 : x];
                unsigned ab = avg2(a, b), cd = avg2(c, d);
                d0[2 * x] = a; d0[2 * x + 1] = ab;
                d1[2 * x] = avg2(a, c); d1[2 * x + 1] = avg2(ab, cd);
            }
        }
        return;
    }
    /* any other mode: nearest, aspect-fit, black bars */
    for (unsigned y = h * part / parts; y < h * (part + 1) / parts; y++) {
        unsigned *row = (unsigned *)(dst + (size_t)y * pitch);
        if (y < y0 || y >= y0 + fh) { memset(row, 0, (size_t)w * 4); continue; }
        const unsigned *s = px + (size_t)((uint64_t)(y - y0) * IH / fh) * IW;
        for (unsigned x = 0; x < x0; x++) row[x] = 0;
        for (unsigned x = 0; x < fw; x++) row[x0 + x] = s[(uint64_t)x * IW / fw];
        for (unsigned x = x0 + fw; x < w; x++) row[x] = 0;
    }
}

void boot_anim_blit(unsigned char *dst, unsigned w, unsigned h, unsigned pitch,
                    int *ox, int *oy, int *ow, int *oh)
{
    boot_anim_fit(w, h, ox, oy, ow, oh);
    boot_anim_blit_part(dst, w, h, pitch, 0, 1);
}
