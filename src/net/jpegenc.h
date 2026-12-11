// jpegenc.h - small baseline JPEG encoder for the browser viewer (view.c).
// 4:2:0, the Annex K quantisation and Huffman tables, float AAN DCT. It
// encodes in slices of MCU rows (16 pixel rows), so the caller can spread
// a frame over several short time slices. (agent H) GPL-2.0-or-later.
#ifndef JPEGENC_H
#define JPEGENC_H
#include <stdint.h>

struct jpe {
    // input: XRGB8888 (0x00RRGGBB), w x h, pitch in pixels
    const uint32_t *px;
    int w, h, pitch;
    // output
    uint8_t *out;
    uint32_t cap, len;
    int overflow;                       // out of room: the frame is useless
    // state
    int mcu_y;                          // next MCU row
    int dc[3];
    uint32_t bits;
    int nbits;
    float fdtbl[2][64] __attribute__((aligned(16)));   // 1/(q*scale), transposed layout
};

// Writes the headers (quality 1..100). 0 = ok.
int jpe_begin(struct jpe *e, const uint32_t *px, int w, int h, int pitch, int quality, uint8_t *out, uint32_t cap);
// Encodes up to `rows` MCU rows; returns 1 once the frame is complete (EOI
// written, e->len final), 0 while rows remain, -1 on overflow.
int jpe_rows(struct jpe *e, int rows);
static inline int jpe_mcu_rows(const struct jpe *e) { return (e->h + 15) / 16; }

#endif
