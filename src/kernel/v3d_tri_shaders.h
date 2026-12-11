// v3d_tri_shaders.h - QPU code for the first triangle (V3D 4.2), generated.
//
// Compiled on the dev PC by Mesa's V3D compiler (src/broadcom/compiler, MIT,
// Copyright (C) 2016-2019 Broadcom), driven through Mesa's v3dv Vulkan driver
// on Mesa's v3d drm-shim (V3D_GPU_ID=42, V3D_DEBUG=cl,vs,fs,cs,qpu) by
// tools/v3d-ref/tri.c with these GLSL shaders (glslangValidator -V):
//
//   VS: layout(location=0) in vec2 pos; layout(location=1) in vec3 col;
//       layout(location=0) out vec3 vcol;
//       void main() { gl_Position = vec4(pos, 0.0, 1.0); vcol = col; }
//   FS: layout(location=0) in vec3 vcol; layout(location=0) out vec4 o;
//       void main() { o = vec4(vcol, 1.0); }
//
// Mesa git 2e34725b845a. Disassembly from Mesa's own QPU disassembler.

#ifndef V3D_TRI_SHADERS_H
#define V3D_TRI_SHADERS_H
#include <stdint.h>

static const uint64_t tri_vs_code[23] = {
    0x3c403186bb800000ull,  // nop ; nop ; ldunif (vp_x_scale)
    0x3d903186bb800000ull,  // nop ; nop ; ldunifrf.r0 (0x00000000 / 0.000000)
    0x3d906183bc800000ull,  // ldvpmv_in rf3, r0 ; nop ; ldunifrf.r1 (0x00000001 / 0.000000)
    0x5590a044bcb810c0ull,  // ldvpmv_in rf4, r1 ; fmul r1, rf3, r5 ; ldunifrf.r2 (0x00000002 / 0.000000)
    0x3d90e185bc802000ull,  // ldvpmv_in rf5, r2 ; nop ; ldunifrf.r3 (0x00000003 / 0.000000)
    0x3d912186bc803000ull,  // ldvpmv_in rf6, r3 ; nop ; ldunifrf.r4 (0x00000004 / 0.000000)
    0x3d902187bc804000ull,  // ldvpmv_in rf7, r4 ; nop ; ldunifrf.r0 (vp_y_scale)
    0x54402080f81bc105ull,  // stvpmv r4, rf5 ; fmul r2, rf4, r0 ; ldunif (0x00000005 / 0.000000)
    0x3c402180f8835180ull,  // stvpmv r5, rf6 ; nop ; ldunif (0x00000006 / 0.000000)
    0x3c003183f6801000ull,  // ffloor r3, r1 ; nop
    0x3c402180f88351c0ull,  // stvpmv r5, rf7 ; nop ; ldunif (0x00000000 / 0.000000)
    0x3c003180f583b000ull,  // ftoiz r0, r3 ; nop
    0x3c402180f8805000ull,  // stvpmv r5, r0 ; nop ; ldunif (vp_z_offset)
    0x3d90b184f6802000ull,  // ffloor r4, r2 ; nop ; ldunifrf.r2 (0x00000001 / 0.000000)
    0x3d90f181f583c000ull,  // ftoiz r1, r4 ; nop ; ldunifrf.r3 (0x00000002 / 0.000000)
    0x3c002180f880a000ull,  // stvpmv r2, r1 ; nop
    0x3c402180f882b000ull,  // stvpmv r3, r5 ; nop ; ldunif (0x3f800000 / 1.000000)
    0x3d913186bb800000ull,  // nop ; nop ; ldunifrf.r4 (0x00000003 / 0.000000)
    0x3c002180f882c000ull,  // stvpmv r4, r5 ; nop
    0x3c003186bb816000ull,  // vpmwt - ; nop
    0x3c203186bb800000ull,  // nop ; nop ; thrsw
    0x3c003186bb800000ull,  // nop ; nop
    0x3c003186bb800000ull,  // nop ; nop
};

static const uint64_t tri_cs_code[18] = {
    0x3c403186bb800000ull,  // nop ; nop ; ldunif (0x00000000 / 0.000000)
    0x3d903186bb800000ull,  // nop ; nop ; ldunifrf.r0 (0x00000000 / 0.000000)
    0x3d906183bc800000ull,  // ldvpmv_in rf3, r0 ; nop ; ldunifrf.r1 (0x00000001 / 0.000000)
    0x3d90a184bc801000ull,  // ldvpmv_in rf4, r1 ; nop ; ldunifrf.r2 (vp_x_scale)
    0x559120c0f85b00c0ull,  // stvpmv r0, rf3 ; fmul r3, rf3, r2 ; ldunifrf.r4 (vp_y_scale)
    0x5590a040f89b1100ull,  // stvpmv r1, rf4 ; fmul r1, rf4, r4 ; ldunifrf.r2 (0x00000002 / 0.000000)
    0x3c003180f6803000ull,  // ffloor r0, r3 ; nop
    0x3c402180f882a000ull,  // stvpmv r2, r5 ; nop ; ldunif (0x3f800000 / 1.000000)
    0x3d903183f5838000ull,  // ftoiz r3, r0 ; nop ; ldunifrf.r0 (0x00000003 / 0.000000)
    0x3c402180f8828000ull,  // stvpmv r0, r5 ; nop ; ldunif (0x00000004 / 0.000000)
    0x3c003184f6801000ull,  // ffloor r4, r1 ; nop
    0x3c402180f881d000ull,  // stvpmv r5, r3 ; nop ; ldunif (0x00000005 / 0.000000)
    0x3c003181f583c000ull,  // ftoiz r1, r4 ; nop
    0x3c002180f880d000ull,  // stvpmv r5, r1 ; nop
    0x3c003186bb816000ull,  // vpmwt - ; nop
    0x3c203186bb800000ull,  // nop ; nop ; thrsw
    0x3c003186bb800000ull,  // nop ; nop
    0x3c003186bb800000ull,  // nop ; nop
};

static const uint64_t tri_fs_code[8] = {
    0x3d103186bb800000ull,  // nop ; nop ; ldvary.r0
    0x5510b046bbc00000ull,  // nop ; fmul r1, r0, rf0 ; ldvary.r2
    0x553120c305ca9000ull,  // fadd rf3, r1, r5 ; fmul r3, r2, rf0 ; thrsw; ldvary.r4
    0x5420200405d2b000ull,  // fadd rf4, r3, r5 ; fmul r0, r4, rf0 ; thrsw
    0x3c00218505828000ull,  // fadd rf5, r0, r5 ; nop
    0x3c2031873583e0c4ull,  // vfpack tlb, rf3, rf4 ; nop ; thrsw
    0x3de031873583e168ull,  // vfpack tlb, rf5, 0x3f800000 ; nop
    0x3c003186bb800000ull,  // nop ; nop
};

// Uniform streams as v3dv wrote them for a 256x256 viewport, depth [0,1]:
// vp_x_scale = vp_y_scale = 32768.0 (half size in 1/256 px), vp_z_offset 0,
// the small integers are VPM read/write offsets.
static const uint32_t tri_vs_unif[15] = {
    0x47000000, 0, 1, 2, 3, 4, 0x47000000, 5, 6, 0, 0x00000000, 1, 2, 0x3f800000, 3 };
static const uint32_t tri_cs_unif[10] = {
    0, 0, 1, 0x47000000, 0x47000000, 2, 0x3f800000, 3, 4, 5 };

#endif
