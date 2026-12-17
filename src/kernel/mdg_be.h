// mdg_be.h - the pgl-mini back end interface (mdg.h): the V3D (mdg_v3d.c) or
// the host's reference rasteriser (test/mdg/mdg_soft.c). GPL-2.0-or-later.
#ifndef MDG_BE_H
#define MDG_BE_H
#include <stdint.h>
#include "mdg.h"

// Reserve everything for frames up to w x hmax and the two atlases
// (MDG_MASK_W x MDG_MASK_H nearest, MDG_IMG_W x MDG_IMG_H linear). 0 = ok.
int  mdgb_init(int w, int hmax);
// 1 = a frame may be built now: up, and no job of ours still queued or running.
// Polls a pending job (no wait).
int  mdgb_idle(void);
int  mdgb_up(void);
// Write texels (RGBA8 words, byte 0 = R) into an atlas. Only while idle.
void mdgb_tex_store(int tex, int x, int y, int w, int h, const uint32_t *rgba, int stride);
// This frame's vertex memory (cap vertices).
struct mdg_vtx *mdgb_vertices(int *cap);
// Draw the batches over a clear frame w x h and wait up to budget_us.
// MDG_OK and the XRGB frame in *out, MDG_TIMEOUT (job left pending: the back
// end reports busy until it ends), or MDG_FAILED.
int  mdgb_render(int w, int h, const struct mdg_batch *b, int nb, int nv, uint32_t budget_us, const uint32_t **out);
uint64_t mdgb_now_us(void);

#endif
