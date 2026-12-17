// Mini-dash glass. CPU filter for scaled or layered scanout and non-V3D builds.
// A live panel refreshes at commit time. Static openings reuse their backdrop.
// GPL-2.0-or-later.
#ifndef SYSUI_GLASS_H
#define SYSUI_GLASS_H
#include <stdint.h>

// The shell may spend one frame resolving and uploading a preview,
// followed by a lighter frame that reuses it. Avoid putting both jobs
// on the same flip. Never defer twice or starve continuous producers.
struct sg_pacer { uint64_t last; int deferred; };
static inline int sg_due(struct sg_pacer *p, uint64_t now, int uploaded)
{
    uint64_t age = now - p->last;
    if (p->last && age < 31000) return 0;
    if (p->last && uploaded && !p->deferred && age < 80000) {
        p->deferred = 1;
        return 0;
    }
    p->deferred = 0;
    p->last = now;
    return 1;
}

#define SG_SCALE   8            // the small copy: 1/8 of the screen (1920 -> 240, as the dashboard's)
#define SG_MARGIN  4            // small pixels sampled left of the panel, so the blur reaches in from beside it
#define SG_KEEP_DARK  148       // of 256: how much of the blurred frame shows (the dashboard's TK_GLASS_KEEP 0.58)
#define SG_KEEP_LIGHT 108       // light theme (TK_GLASS_KEEP_LIGHT 0.42)
#define SG_LUMA_MAX   72        // dark theme: no brighter than this (white text stays readable over a white game)
#define SG_LUMA_MIN   206       // light theme: no darker than this (dark text over a black frame)

// One plane as shown (hvs_planes): XRGB8888 source scaled to dw x dh at (x, y);
// plane-wide alpha (0..0xFFF), times the pixel's alpha when argb.
struct sg_plane {
    const uint32_t *buf;
    unsigned sw, sh, pitch;     // pitch in bytes
    int x, y;
    unsigned dw, dh, alpha12;
    int argb;
};

// The screen's pixels in (rx, ry, rw, rh) blended bottom to top from the
// planes, box-averaged (all pixels) down by SG_SCALE into out
// (rw / SG_SCALE x rh / SG_SCALE). Uncovered = black.
void sg_sample(const struct sg_plane *pl, int n, int rx, int ry, int rw, int rh, uint32_t *out);

// The dashboard's Glass blur on the small copy (its bg_job_run): 100% is
// three box passes of radius 3, with fractional edge taps for smaller
// strengths. 0 = none.
void sg_blur(uint32_t *b, int w, int h, int strength);

// Tint like the dashboard's blurred glass: keep/256 of the frame plus the
// tint for the rest, and (dark theme) a faint lift towards the top; then
// brightness held to SG_LUMA_MAX (dark) / SG_LUMA_MIN (light) for the text.
void sg_tint(uint32_t *b, int w, int h, uint32_t tint, unsigned keep256, int light);

// Bilinear scale-up of src's columns [cx, cx + cw) to dst (dw x dh, stride in pixels).
void sg_upscale(const uint32_t *src, int sw, int sh, int cx, int cw, uint32_t *dst, int dw, int dh, int stride);

// All of it: the panel's background (pw x ph at screen (px, 0)) into dst.
// -> 0, or -1 (bad sizes / no memory: dst untouched). us_*: optional timings
// filled by the caller's clock (NULL = none).
typedef uint64_t (*sg_clock)(void);
int sg_build(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
             uint32_t *dst, sg_clock clk, uint32_t us[3]);

// The small, blurred and tinted copy alone (malloc'd, lw x lh; the panel is
// its columns [cx, cx + pw / SG_SCALE)), for the GPU to scale (mdg.h); 0 on
// bad sizes / no memory. us: sample, blur + tint.
uint32_t *sg_build_small(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
                         int *lw, int *lh, int *cx, sg_clock clk, uint32_t us[2]);
// reuse, if supplied, must match the same input geometry.
uint32_t *sg_build_small_into(const struct sg_plane *pl, int n, int px, int pw, int ph, int strength, uint32_t tint, int light,
                         int *lw, int *lh, int *cx, sg_clock clk, uint32_t us[2], uint32_t *reuse);

// Glass dim (theme.json "glass_dim", 50..100, dark theme; the dashboard's
// look_dim): the darkening (256 - keep) scales with dim / 75; 75 = the look
// before the setting. Light theme: SG_KEEP_LIGHT. dim <= 0 = 75.
unsigned sg_keep(int light, int dim);
// The dim sg_build / sg_build_small use (the mini-dash sets it at open).
void sg_set_dim(int dim);

// docs/modal-apps.md "Window glass": the glass under a guest window (a modal app or a
// microapp): the screen's pixels behind (x, y, w, h) on a sw x sh screen,
// sampled with SG_MARGIN small pixels either side, blurred, tinted and
// dimmed, scaled up to w x h, opaque inside a rounded rectangle of corner
// radius r (anti-aliased as pinui's pui_rrect, transparent outside) into
// dst (ARGB, stride in pixels). -> 0, or -1 (bad sizes / no memory).
// The same rounded rectangle in one colour (no memory for the small copy).
void sg_fill_window(int w, int h, int r, uint32_t argb, uint32_t *dst, int stride);
int sg_build_window(const struct sg_plane *pl, int n, int sw, int sh, int x, int y, int w, int h, int r,
                    int strength, uint32_t tint, int light, int dim, uint32_t *dst, int stride);

#endif
