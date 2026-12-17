// mdg.h - "pgl mini": the mini-dash drawn on the GPU (os7/MINIDASH-TABS.md, D).
// GPL-2.0-or-later.
//
// The mini-dash's drawing kit (sysui_draw.c) keeps one set of primitives:
// fills, rounded rects (gradient), coverage masks (text, icons, pad glyphs,
// shapes) and images (album art, the glass backdrop). A surface with a frame
// builder attached (surf.rec) turns each primitive into textured quads over
// two atlases and an optional live backdrop texture:
//   - the mask atlas: white RGB, coverage in A, sampled nearest (1:1, exact);
//     a white block at (0,0) serves the fills and rect parts;
//   - the image atlas: RGBA with a 1 px replicated border, sampled linear
//     (also used for the CPU-filtered backdrop fallback).
//   - the V3D-filtered backdrop lives in a separate bilinear texture.
// Rounded rects are nine-sliced: the corners are a coverage mask computed
// with the CPU's formula (so edges match it), the rest plain quads.
// Consecutive quads with the same atlas and clip share one draw.
//
// The back end (mdg_be.h) is the V3D (mdg_v3d.c, memory reserved at boot,
// jobs queued alongside the game's) or, on the host, a reference
// rasteriser (test/mdg/mdg_soft.c). Whenever the GPU can't give a frame in
// time (busy, hung, faulted, an atlas overflow) the caller draws that frame
// with the CPU instead: same primitives, no recorder.
#ifndef MDG_H
#define MDG_H
#include <stdint.h>

#define MDG_RESERVE_BYTES ((10u << 20) + (160u << 10))       // GPU pool kept for the mini-dash from boot
#define MDG_MASK_W 1024                    // mask atlas (RGBA8)
#define MDG_MASK_H 512
#define MDG_IMG_W  512                     // image atlas (RGBA8)
#define MDG_IMG_H  512
#define MDG_MAX_BATCH 512
#define MDG_SCRATCH  (192u << 10)          // per frame: transient masks / images (bytes)

enum { MDG_TEX_MASK, MDG_TEX_IMAGE, MDG_TEX_GLASS, MDG_NTEX };

// A 640x1080 panel with a 32px left guard band, in 8x8 blocks.
#define MDG_GLASS_W 84
#define MDG_GLASS_H 135
// Frame results (mdg_end).
enum {
    MDG_OK = 0,
    MDG_OFF = -1,       // no GPU renderer (not built, V3D down, disabled after faults)
    MDG_BUSY = -2,      // an earlier frame's job hasn't finished: CPU this frame
    MDG_TIMEOUT = -3,   // the job didn't finish within the frame budget (it stays pending)
    MDG_FAILED = -4,    // the job failed (fault, reset) or couldn't be queued
    MDG_FULL = -5,      // vertex / batch / atlas space ran out (atlases reset for the next try)
};

struct mdg_vtx { float x, y, z, w, s, t, r, g, b, a; };   // = pgl_vtx: clip space (Vulkan, y down), uv, RGBA
struct mdg_batch { uint8_t tex; int16_t cx, cy, cw, ch; int first, count; };

struct mdg_rec {
    int w, h;                   // target size
    int status;                 // MDG_OK while building; MDG_FULL on overflow
    int clip_w, clip_h;         // current clip (the surface's w, h; origin 0,0)
    struct mdg_vtx *v; int nv, cap;
    struct mdg_batch b[MDG_MAX_BATCH]; int nb;
    uint8_t *scratch; uint32_t scratch_used;
    unsigned quads, masks_new, images_new;   // stats
};

// Weak: host tests that link the drawing kit without the renderer (toasts,
// the keyboard, ...) never attach a frame builder, so never call these;
// sysui.c checks mdg_begin is linked before it tries a GPU frame.
#define MDG_WEAK __attribute__((weak))

// ---- the frame (sysui.c) ----------------------------------------------------
MDG_WEAK int  mdg_init(void);                        // boot, after v3d_init: reserve + upload; 0 = GPU renderer ready
MDG_WEAK int  mdg_available(void);                   // a GPU frame may be tried now (up, not pending, not disabled)
// Start a frame of w x h. 0 = recording (draw with surf.rec = r), else the
// MDG_* reason to draw this frame with the CPU.
MDG_WEAK int  mdg_begin(struct mdg_rec *r, int w, int h);
// Finish: render, wait up to the frame budget. Returns the XRGB frame
// (pitch w * 4, non-cacheable GPU memory the HVS can show) or 0 with *status
// set (then draw the frame with the CPU).
MDG_WEAK const uint32_t *mdg_end(struct mdg_rec *r, int *status);
MDG_WEAK void mdg_set_enabled(int on);              // a switch for A/B checks (default on)
struct mdg_stats { unsigned frames, cpu_frames, busy, timeouts, failures, full; unsigned last_us, max_us; };
MDG_WEAK void mdg_get_stats(struct mdg_stats *s);
MDG_WEAK const char *mdg_status_name(int st);

// V3D backdrop, refreshed independently of the retained panel batches.
// -1: software path, 0: previous texture still valid, 1: new texture.
struct sg_plane;
struct app_plane_hw;
MDG_WEAK int mdgb_preview(const struct app_plane_hw *, int n, unsigned sw, unsigned sh,
                          uint32_t va, uint32_t available, unsigned w, unsigned h, unsigned radius);
MDG_WEAK int mdgb_glass(const struct sg_plane *planes, int n, int left, int strength, uint32_t tint,
                        unsigned keep, int light, int reuse);
MDG_WEAK void mdgb_glass_read(uint32_t *dst);
MDG_WEAK void mdg_glass_quad(struct mdg_rec *r);
// ---- primitives (sysui_draw.c and friends; clip = the current surface) -------
MDG_WEAK void mdg_clip(struct mdg_rec *r, int w, int h);
MDG_WEAK void mdg_fill(struct mdg_rec *r, int x, int y, int w, int h, uint32_t rgb, unsigned a255);
MDG_WEAK void mdg_rrect(struct mdg_rec *r, int x, int y, int w, int h, int rad, uint32_t c0, uint32_t c1, int grad);
// A coverage mask a (w x h, stride bytes) in colour rgb. stable: a is static
// data (glyph / icon bitmaps): cached by address; else cached by content.
MDG_WEAK void mdg_mask(struct mdg_rec *r, int x, int y, int w, int h, const uint8_t *a, int stride, uint32_t rgb, int stable);
// An image (0xAARRGGBB, straight alpha if has_alpha else opaque) sw x sh,
// its texels [u0, u1) x [v0, v1) (in source pixels) drawn to (dx, dy, dw, dh),
// bilinear. Cached by content.
MDG_WEAK void mdg_image(struct mdg_rec *r, int dx, int dy, int dw, int dh, const uint32_t *px, int sw, int sh, int stride,
               float u0, float v0, float u1, float v1, int has_alpha);
// Transient pixels for one primitive (zeroed), valid until mdg_end; 0 when full.
MDG_WEAK void *mdg_scratch(struct mdg_rec *r, uint32_t bytes);

// The rounded-rect corner coverage, as the CPU draws it (sysui_draw.c rrect):
// pixel (i, j) of the top-left r x r corner, 0..255.
static inline unsigned mdg_corner_cov(int i, int j, int r, float (*sqrt_fn)(float))
{
    float dx = (float)r - (i + 0.5f), dy = (float)r - (j + 0.5f);
    float d = sqrt_fn(dx * dx + dy * dy) - (float)r;
    if (d >= 0.5f) return 0;
    if (d > -0.5f) return (unsigned)((0.5f - d) * 255.0f);
    return 255;
}

#endif
