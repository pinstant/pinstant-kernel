// hvsview.h - the "view set": a second set of display planes (a game's
// picture) laid out for the whole screen and shown inside a rectangle, under
// or over the front program's own planes (the dashboard's morph between a
// game's card and full screen). This file is the arithmetic: the rectangle
// mapping, which scaler each axis needs, the line-buffer budget and the
// display-list words. Pure: no hardware; host-tested (test/hvs_view_host).
// hvs.c owns the registers and calls it. docs/live-view.md.
//
// Scaler words follow Linux drivers/gpu/drm/vc4/vc4_plane.c (GPL-2.0, as
// hvs.c): vc4_get_scaling_mode(), vc4_write_ppf(), vc4_write_tpz(),
// vc4_lbm_size() and the HVS5 plane layout of vc4_plane_mode_set().
// GPL-2.0-or-later. Agent D.
#ifndef HVSVIEW_H
#define HVSVIEW_H
#include <stdint.h>
#include "appplane.h"

struct hvs_view_rect { int32_t x, y; uint32_t w, h; };

// Per-axis scaler. PPF (polyphase, Mitchell) covers enlarging and shrinking
// down to 2/3; below that the HVS needs TPZ (trapezoid: an area average).
#define HVSV_PPF 0
#define HVSV_TPZ 1
// The most a view may shrink: source / HVSV_MAX_SHRINK per axis. The TPZ
// scale field is 5.16 fixed point (< 32); 16 keeps well inside it.
#define HVSV_MAX_SHRINK 16
#define HVSV_PLANE_WORDS_MAX 18          // dlist words of the largest plane (one axis PPF, one TPZ)

struct hvs_view_plane {
    uint64_t addr;                       // first shown pixel (ARM physical)
    uint32_t sw, sh, pitch;              // source
    int32_t  x, y;                       // on the output, >= 0
    uint32_t dw, dh;                     // size on the output
    uint32_t a12;                        // plane alpha 0..0xFFF
    uint8_t  argb, nearest;
    uint8_t  unity;                      // 1:1 and opaque: no scaler, no line buffer
    uint8_t  xmode, ymode;               // HVSV_* (scaled planes)
    uint32_t lbm;                        // line-buffer base word (scaled planes)
    uint32_t lbm_words;
};

// vc4_get_scaling_mode(): PPF while 3 * dst >= 2 * src, else TPZ.
// Fit the complete logical canvas to the left of a right-docked panel.
int hvsview_beside(uint32_t w, uint32_t h, uint32_t panel, struct hvs_view_rect *r);
int hvsview_mode(uint32_t src, uint32_t dst);
// vc4_write_ppf(): the PPF scaling word (hvs.c ppf_word()).
uint32_t hvsview_ppf(uint32_t src, uint32_t dst);
// vc4_write_tpz(): word 0 (scale 16.16 in bits 28..8, phase 0); *recip =
// word 1 (0xFFFFFFFF / scale, 16 bits).
uint32_t hvsview_tpz(uint32_t src, uint32_t dst, uint32_t *recip);
// vc4_lbm_size() for an RGB plane, in HVS5 words (4 pixels each), rounded up
// to 64 words like hvs.c's other planes.
uint32_t hvsview_lbm_words(uint32_t sw, uint32_t dw, int xmode, int ymode);

// Map planes laid out for a scr_w x scr_h screen (in[0..n), bottom to top,
// as appplane_build() made them) into the rectangle r of the output:
// every destination rectangle is scaled by r / screen, so letterboxed and
// multi-plane sets keep their look. alpha255 multiplies each plane's alpha.
// Line buffers are taken from lbm_base upwards, at most lbm_cap words.
// Planes that come out empty are left out. -> planes written to out (>= 0),
//   HVSV_E_RECT   r is empty or lies outside out_w x out_h
//   HVSV_E_SMALL  a plane would shrink by more than HVSV_MAX_SHRINK
//   HVSV_E_LBM    the line buffers do not fit
#define HVSV_E_RECT  (-1)
#define HVSV_E_SMALL (-2)
#define HVSV_E_LBM   (-3)
int hvsview_map(const struct app_plane_hw *in, int n, uint32_t scr_w, uint32_t scr_h,
                const struct hvs_view_rect *r, uint32_t out_w, uint32_t out_h, uint32_t alpha255,
                uint32_t lbm_base, uint32_t lbm_cap, struct hvs_view_plane *out);

// The display-list words of one plane. kern = dlist offset of the Mitchell
// PPF kernel, kern_nearest = of the nearest-neighbour one. -> words written
// (8 unity; 15 TPZ/TPZ; 17 PPF/PPF; 18 mixed).
int hvsview_words(uint32_t *d, const struct hvs_view_plane *p, uint32_t kern, uint32_t kern_nearest);
#endif
