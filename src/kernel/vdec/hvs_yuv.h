// hvs_yuv.h - HVS5 (BCM2711) display-list entry for a YUV 4:2:0 plane in
// the "SAND128" column layout (NV12, 128-byte columns) that the HEVC
// decoder writes. Pure dlist encoding: hvs.c decides where it goes and
// owns the filter kernel and line-buffer (LBM) space. Gate: USE_VDEC.
//
// Word layouts and scaler setup follow Linux drivers/gpu/drm/vc4
// (vc4_plane.c vc4_plane_mode_set() HVS5 branch, vc4_regs.h),
// GPL-2.0 like this project.
// SPDX-License-Identifier: GPL-2.0-only
#ifndef VDEC_HVS_YUV_H
#define VDEC_HVS_YUV_H

#include <stdint.h>

#ifndef USE_VDEC
#define USE_VDEC 0
#endif

enum { HVS_YUV_BT601 = 0, HVS_YUV_BT709 = 1 };

struct hvs_yuv {
    uint64_t y_phys;            // luma, ARM physical (< 1 GB), 128-byte aligned
    uint64_t c_phys;            // interleaved CbCr, same column layout
    uint32_t col_height;        // rows per 128-byte column (SAND "param")
    uint32_t src_x, src_y;      // crop origin (luma samples)
    uint32_t src_w, src_h;      // crop size
    int32_t  dst_x, dst_y;      // on screen (must be >= 0)
    uint32_t dst_w, dst_h;
    int      matrix;            // HVS_YUV_BT601 / HVS_YUV_BT709
    int      full_range;
    uint32_t alpha12;           // 0..0xFFF, 0xFFF = opaque
    uint32_t kernel_off;        // dlist word offset of the PPF filter kernel (hvs.c)
    uint32_t lbm_base;          // LBM word address for this plane (hvs.c)
};

// Max words one entry takes (ctl..kernel pointers).
#define HVS_YUV_MAX_WORDS 32

// LBM words the plane needs (0 = none).
uint32_t hvs_yuv_lbm_words(const struct hvs_yuv *p);

// Write the entry at d. Returns the word count, or 0 if the geometry is
// unsupported (then nothing is written).
int hvs_yuv_plane(volatile uint32_t *d, const struct hvs_yuv *p);

#endif
