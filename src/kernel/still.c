// still.c - see still.h. GPL-2.0-or-later. Agent D.
#include "still.h"
#include <string.h>

uint32_t still_sum(const void *data, size_t n)
{
    const uint8_t *p = data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

void still_hdr_fill(struct still_hdr *h, uint32_t w, uint32_t hgt, uint32_t codec, uint32_t data_bytes,
                    uint32_t raw_sum, uint32_t src_w, uint32_t src_h, int64_t created_unix)
{
    memset(h, 0, sizeof *h);
    memcpy(h->magic, STILL_MAGIC, 8);
    h->version = STILL_VERSION;
    h->hdr_bytes = sizeof *h;
    h->width = w; h->height = hgt;
    h->format = STILL_FMT_XRGB8888;
    h->codec = codec;
    h->raw_bytes = w * hgt * 4;
    h->data_bytes = data_bytes;
    h->raw_sum = raw_sum;
    h->src_width = src_w; h->src_height = src_h;
    h->created_unix = created_unix;
}

int still_hdr_check(const struct still_hdr *h, uint64_t file_bytes)
{
    if (memcmp(h->magic, STILL_MAGIC, 8) || h->version != STILL_VERSION) return -1;
    if (h->hdr_bytes < sizeof *h || h->hdr_bytes > 4096) return -1;
    if (!h->width || !h->height || h->width > STILL_MAX_SIDE || h->height > STILL_MAX_SIDE) return -1;
    if (h->format != STILL_FMT_XRGB8888) return -1;
    if (h->codec != STILL_CODEC_RAW && h->codec != STILL_CODEC_ZSTD) return -1;
    if (h->raw_bytes != h->width * h->height * 4) return -1;
    if (!h->data_bytes || (h->codec == STILL_CODEC_RAW && h->data_bytes != h->raw_bytes)) return -1;
    if (h->data_bytes > h->raw_bytes + (h->raw_bytes >> 3) + 1024) return -1;   // no codec grows it more
    if (file_bytes < (uint64_t)h->hdr_bytes + h->data_bytes) return -1;
    return 0;
}

void still_downscale(const uint32_t *src, unsigned sw, unsigned sh, unsigned src_stride,
                     uint32_t *dst, unsigned dw, unsigned dh)
{
    if (!src || !dst || !sw || !sh || !dw || !dh) return;
    for (unsigned y = 0; y < dh; y++) {
        unsigned y0 = (unsigned)((uint64_t)y * sh / dh), y1 = (unsigned)((uint64_t)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (unsigned x = 0; x < dw; x++) {
            unsigned x0 = (unsigned)((uint64_t)x * sw / dw), x1 = (unsigned)((uint64_t)(x + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, n = (x1 - x0) * (y1 - y0);
            for (unsigned yy = y0; yy < y1; yy++) {
                const uint32_t *row = (const uint32_t *)((const uint8_t *)src + (size_t)yy * src_stride);
                for (unsigned xx = x0; xx < x1; xx++) {
                    uint32_t p = row[xx];
                    r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255;
                }
            }
            dst[(size_t)y * dw + x] = 0xFF000000u | (((r + n / 2) / n) << 16) | (((g + n / 2) / n) << 8) | ((b + n / 2) / n);
        }
    }
}
