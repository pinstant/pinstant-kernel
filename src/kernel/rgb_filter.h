// Integer reductions of opaque linear scanout. GPL-2.0-or-later.
#ifndef RGB_FILTER_H
#define RGB_FILTER_H
#include <stdint.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

// Batch linear scanout reads. On the Pi a separate uncached transaction
// per pixel costs more than the entire frame budget. Stream each source
// row once, then use cached pixels for repeated polyphase coordinates.
static inline void rgb_read_row(uint32_t *dst, const uint32_t *src, int count)
{
#ifdef __ARM_NEON
    while (count >= 16) {
        uint32x4_t a=vld1q_u32(src), b=vld1q_u32(src+4), c=vld1q_u32(src+8), d=vld1q_u32(src+12);
        vst1q_u32(dst,a); vst1q_u32(dst+4,b); vst1q_u32(dst+8,c); vst1q_u32(dst+12,d);
        src+=16; dst+=16; count-=16;
    }
#endif
    while (count-- > 0) *dst++ = *src++;
}

// Exact 2, 4 or 8 square area average. Keep channels in separate lanes.
static inline uint32_t rgb_box(const uint32_t *src, unsigned pitch, unsigned side)
{
#ifdef __ARM_NEON
    if (side == 8) {
        uint16x8_t r = vdupq_n_u16(0), g = r, b = r;
        for (unsigned i = 0; i < 8; ++i) {
            uint8x8x4_t c = vld4_u8((const uint8_t *)src + i*pitch);
            b = vaddw_u8(b, c.val[0]);
            g = vaddw_u8(g, c.val[1]);
            r = vaddw_u8(r, c.val[2]);
        }
        return ((vaddvq_u16(r)+32)/64 << 16) | ((vaddvq_u16(g)+32)/64 << 8) | ((vaddvq_u16(b)+32)/64);
    }
#endif
    unsigned rb = 0, g = 0, n = side*side;
    for (unsigned y=0; y<side; ++y) {
        const uint32_t *s = (const uint32_t *)((const uint8_t *)src + y*pitch);
        for (unsigned x=0; x<side; ++x) {
            rb += s[x] & 0xff00ff;
            g += s[x] & 0xff00;
        }
    }
    return (((rb + n/2*0x10001)/n) & 0xff00ff) | (((g + n/2*256)/n) & 0xff00);
}
#endif
