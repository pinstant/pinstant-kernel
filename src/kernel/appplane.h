// appplane.h - an app's display_commit plane set, checked and laid out for
// the HVS (hvs.c). Pure: no hardware, host-tested (test/appplane_host).
// GPL-2.0-or-later. Agent A.
//
// An app gets up to APP_PLANES_MAX ordinary planes, bottom to top, under
// the kernel's own (guest windows, debug log, mini-dash, toasts, the
// pointer), which are not counted. A decoded NV12 (SAND128) frame may be
// the bottom plane (abi.c checks its layout); every other plane is RGB.
#ifndef APPPLANE_H
#define APPPLANE_H
#include <stdint.h>
#include "pin_abi.h"

#define APP_PLANES_MAX 4
// HVS line buffer (LBM) words the app's scaled RGB planes may use together:
// words 0..24575, below the guest scrim's and the bars' (hvs.c). A scaled
// plane needs its source width x 4 words (vc4_lbm_size(), HVS5), rounded
// up to 64; unity planes need none. 6144 source pixels across all of them.
#define APP_LBM_WORDS 24576

struct app_bo {                  // the BO behind plane i (caller resolves the handle)
    uint64_t addr;               // ARM physical = kernel map of byte 0
    uint64_t size;
    int      ok;                 // 0: no such BO (PIN_E_BADF)
};

struct app_plane_hw {            // one RGB plane, clipped to the screen
    uint64_t addr;               // first shown pixel
    uint32_t sw, sh, pitch;      // source (after clipping)
    int32_t  x, y;               // screen position, >= 0
    uint32_t dw, dh;             // size on screen, inside it
    uint32_t a12;                // plane alpha 0..0xFFF
    uint8_t  argb;               // per-pixel alpha (times a12)
    uint8_t  scaled;             // through the PPF scaler (needs LBM)
    uint8_t  nearest;            // PIN_FILTER_NEAREST
    uint32_t lbm;                // LBM base word (scaled only)
};

struct app_plane_set {
    int      n;                  // RGB planes to show, bottom to top
    struct app_plane_hw p[APP_PLANES_MAX];
    int      yuv;                // index (into the app's array) of the NV12 bottom plane, -1 none
    int32_t  yuv_x, yuv_y;       // its screen rectangle (dst 0,0 = fitted)
    uint32_t yuv_w, yuv_h;
    uint32_t lbm_used;           // words
};

// Check planes[0..count) against their BOs and the screen, and lay them
// out. 0, or PIN_E_INVAL (bad count, format, size, range, alignment,
// alpha, filter, flags, a shrink below 2/3, NV12 not at the bottom),
// PIN_E_BADF (no such BO), PIN_E_NOMEM (the scaled planes' line buffers
// don't fit APP_LBM_WORDS). max_planes: enabled planes allowed (1 when
// the firmware's framebuffer is used). yuv_ok: NV12 is available.
// Planes entirely off screen or at alpha 0 are valid and not shown.
int appplane_build(const struct pin_plane *planes, uint32_t count, const struct app_bo *bo,
                   uint32_t scr_w, uint32_t scr_h, uint32_t max_planes, int yuv_ok,
                   struct app_plane_set *out);

// dst_w/dst_h 0,0: the source fitted to the screen keeping its aspect,
// centred (letterbox / pillarbox).
void appplane_fit(uint32_t sw, uint32_t sh, uint32_t scr_w, uint32_t scr_h,
                  int32_t *x, int32_t *y, uint32_t *w, uint32_t *h);
#endif
