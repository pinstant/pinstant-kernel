// glassptr.h - the OS mouse pointer's look (docs/pointer.md): a glass arrow
// that refracts and frosts what is under it, with a bevel, a light inner and
// dark outer rim, a soft drop shadow and a jelly bend (the body lags and
// wobbles on a spring while the tip stays on the hotspot).
//
// A port of the renderer of the user's BlobbyMouse (MIT,
// the BlobbyMouse project, Renderer.cs) to C, fixed shape and
// size (a TV at 1080p), no music / drips / pointy modes. Pure: the caller
// fills the background under the pointer and copies the frame to the
// screen. GPL-2.0-or-later (this project).
#ifndef GLASSPTR_H
#define GLASSPTR_H

#include <stdint.h>

#define GP_MAX_W 192                 // frame size bound (arrow + bend + shadow margins)
#define GP_MAX_PIX (GP_MAX_W * GP_MAX_W)
#define GP_SPR_PIX (80 * 128)        // the arrow (height <= 128)
#define GP_CAP_MAX 224               // background capture (arrow + refraction reach + frost)

struct gp_style {
    float height;          // arrow height in screen pixels (default 96, a TV across a room)
    float strength;        // refraction 0..3 (2.8; BlobbyMouse 2.2)
    float bevel;           // 0.1 slab .. 1 domed (0.35)
    float frost;           // 0 clear .. 3 (0.6)
    float outline;         // 0..1 (0.6; BlobbyMouse 0.35)
    float tint_amount;     // 0..1 (0.05; BlobbyMouse 0.08), tint #D8F0FF
    float shadow_opacity;  // 0.35
    float shadow_blur;     // px at 1x (4)
    float shadow_offset;   // px at 1x (3)
    float scale;           // "DPI" scale for frost / shadow (1.5 for a TV at 1080p)
    float bend;            // jelly bend strength 0 (off) .. 2 (1.5)
    float gloss;           // 0 BlobbyMouse's look .. 1 the TV look (edge glow, sheen, broad highlight)
};
void gp_style_default(struct gp_style *s);

struct glassptr {
    struct gp_style st;
    // shape (sprite coordinates, hotspot hx, hy)
    int sw, sh, hx, hy, margin, W, H, max_off;
    float L, max_bend;
    uint32_t spr[GP_SPR_PIX];          // plain arrow, premultiplied ARGB (no background)
    // glass tables (one entry per covered sprite pixel)
    int ng;
    uint16_t g_idx[GP_SPR_PIX];
    int8_t   g_off[GP_SPR_PIX][6];
    uint16_t g_mul[GP_SPR_PIX];
    uint8_t  g_add[GP_SPR_PIX][3];
    uint8_t  g_cov[GP_SPR_PIX];
    uint16_t g_lidx[GP_SPR_PIX];       // ... its index in the layer
    uint32_t g_k[GP_SPR_PIX];          // ... straight colour factor (cov / layer alpha, 16.16)
    uint16_t g_pm[GP_SPR_PIX];         // ... premultiply factor (cov / 255, 0.16)
    float dist[GP_SPR_PIX], hgt[GP_SPR_PIX], hs[GP_SPR_PIX];   // gp_init scratch
    // the layer: glass over its drop shadow (sp px of room around the
    // sprite), premultiplied ARGB; the alpha is fixed at init
    int sp, LW, LH;
    uint32_t layer[GP_MAX_PIX];
    // the frame (W x H, hotspot at margin + hx, margin + hy), straight alpha
    // ARGB as the HVS wants it; clear outside the drawn box
    uint32_t frame[GP_MAX_PIX];
    int bx0, by0, bx1, by1;             // drawn box of the frame (for the caller's copy)
    int mode;                           // what the frame holds: 0 nothing yet, 1 flat, 2 bent
    // motion
    float bend_x, bend_y, bend_vx, bend_vy, vel_x, vel_y, invL2;
    int have_pos;
    float last_x, last_y;
    // the caller's capture (XRGB, cw x ch) and the frost planes (R, G, B, scratch)
    uint32_t cap[GP_CAP_MAX * GP_CAP_MAX];
    uint16_t pl[4][GP_CAP_MAX * GP_CAP_MAX];
    uint16_t sh_a[GP_MAX_PIX], sh_t[GP_MAX_PIX];   // gp_init scratch (the shadow)
    // optional stage timing (the caller sets clk, in us): frost, glass, bend sums
    uint64_t (*clk)(void);
    uint64_t t_us[3];
};

// Build the shape and the glass tables (once, or on a style change).
// struct glassptr is ~1 MB: the kernel keeps it on the heap.
void gp_init(struct glassptr *g, const struct gp_style *st);
// Advance the spring: the pointer is at (x, y) now, dt seconds after the last call.
void gp_step(struct glassptr *g, float x, float y, float dt);
// Is the jelly still moving (keep redrawing)?
int  gp_moving(const struct glassptr *g);
// Where the background capture goes on screen: (cx, cy) of the frame's top
// left minus the refraction reach; size gp_cap_size() square-ish (cw, ch).
void gp_cap_rect(const struct glassptr *g, int px, int py, int *cx, int *cy, int *cw, int *ch);
// Render the frame. cap = the background (XRGB, cw x ch, see gp_cap_rect)
// or 0 for the frosted-only look (unknown background).
void gp_render(struct glassptr *g, const uint32_t *cap, int cw, int ch);

#endif
