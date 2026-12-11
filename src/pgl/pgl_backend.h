// pgl_backend.h - interface between the pgl GL front-end (pgl.c: state,
// matrices, immediate mode, primitive assembly, texture objects) and a
// rasteriser back-end: pgl_v3d.c (the V3D 4.2 GPU, on the Pi) or
// test/quake_host/pgl_soft.c (a reference software rasteriser for host
// tests). GPL-2.0-or-later.
#ifndef PGL_BACKEND_H
#define PGL_BACKEND_H

#include <stdint.h>

// One vertex as the GPU's vertex shader reads it: clip-space position (GL
// convention, z in [-w, w]), texture coordinates, RGBA colour. 40 bytes.
struct pgl_vtx {
    float x, y, z, w;
    float s, t;
    float r, g, b, a;
};

#define PGL_MAX_LEVELS 13           // up to 4096 x 4096

struct pgl_tex {
    unsigned id;
    int w[PGL_MAX_LEVELS], h[PGL_MAX_LEVELS];
    uint32_t *data[PGL_MAX_LEVELS]; // RGBA8 (byte 0 = R), CPU copy, row-major
    int levels;                     // highest level uploaded + 1
    int min_filter, mag_filter;     // GL enums
    int wrap_s, wrap_t;
    void *be;                       // back-end private
};

// Shader variants (fixed set, precompiled for the GPU)
enum { PGL_V_TEX = 0, PGL_V_TEX_ATEST = 1, PGL_V_COLOR = 2, PGL_V_COUNT };

struct pgl_state {
    struct pgl_tex *tex;            // bound texture (variants TEX*)
    uint8_t variant;
    uint8_t blend, depth_test, depth_write;
    uint8_t cull;                   // 0 = off, else GL_FRONT / GL_BACK (with GL_CCW front)
    uint8_t color_mask;             // bit 0..3 = R G B A writes enabled
    uint16_t depth_func;            // GL compare enum
    uint16_t blend_src, blend_dst;  // GL blend factors
    float depth_n, depth_f;         // glDepthRange
    int vp_x, vp_y, vp_w, vp_h;     // glViewport (GL: origin bottom-left)
};

// --- back-end entry points ---
int  pglb_init(int width, int height);          // render target size; 0 = ok
void pglb_begin_frame(void);
// Space for n more vertices in this frame's vertex memory. Returns NULL if
// the frame is full (the draw is dropped).
struct pgl_vtx *pglb_alloc(int n);
// Draw `count` vertices (a triangle list) starting at `first` (a pointer
// previously returned by pglb_alloc, consecutive) with state `st`.
void pglb_draw(const struct pgl_state *st, struct pgl_vtx *first, int count);
// glClear: mask = GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT. `st` gives the
// viewport (the clear covers the whole target, GL clears ignore viewport).
void pglb_clear(unsigned mask, const float rgba[4], float depth);
void pglb_tex_update(struct pgl_tex *t, int level, int x, int y, int w, int h);
void pglb_tex_delete(struct pgl_tex *t);         // texture object is going away
void pglb_end_frame(void);                      // finish + present
void pglb_finish(void);                         // wait for the GPU
void pglb_shutdown(void);                       // free every back-end resource (re-init with pglb_init)

// front-end helpers for back-ends / the platform layer
void pgl_init(int width, int height);
void pgl_swap(void);                            // end of frame (GL_EndRendering)
// Free all textures and back-end resources (the dashboard calls this before
// a game takes the GPU over; pgl_init() brings pgl back).
void pgl_shutdown(void);
// If set, pglb_end_frame() hands finished frames here instead of the default
// platform present (quake_glue_present). Used by the dashboard UI.
extern void (*pgl_present_override)(const void *buf, int w, int h, int pitch);
int  pgl_width(void);
int  pgl_height(void);
struct pgl_stats { unsigned draws, verts, flushes_state, frames, dropped; };
extern struct pgl_stats pgl_stats;

#endif
