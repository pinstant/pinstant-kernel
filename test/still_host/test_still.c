// GPL-2.0-or-later. The still's header rules and downscale. Agent D.
#include "still.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void header(void)
{
    struct still_hdr h;
    still_hdr_fill(&h, STILL_W, STILL_H_PX, STILL_CODEC_ZSTD, 1000, 0x1234, 1920, 1080, 1796000000);
    assert(h.raw_bytes == 960u * 540 * 4 && h.hdr_bytes == 64);
    assert(still_hdr_check(&h, 64 + 1000) == 0);
    assert(still_hdr_check(&h, 64 + 999) == -1);              // truncated
    struct still_hdr b = h; b.magic[7] = '2';
    assert(still_hdr_check(&b, 1 << 20) == -1);               // another magic
    b = h; b.version = 2;
    assert(still_hdr_check(&b, 1 << 20) == -1);               // a version this reader does not know
    b = h; b.width = 0;
    assert(still_hdr_check(&b, 1 << 20) == -1);
    b = h; b.width = 4096; b.raw_bytes = 4096u * 360 * 4;
    assert(still_hdr_check(&b, 1 << 30) == -1);               // absurd size
    b = h; b.raw_bytes += 4;
    assert(still_hdr_check(&b, 1 << 20) == -1);               // does not match the size
    b = h; b.codec = 9;
    assert(still_hdr_check(&b, 1 << 20) == -1);
    b = h; b.codec = STILL_CODEC_RAW;
    assert(still_hdr_check(&b, 1 << 22) == -1);               // raw must be exactly raw_bytes
    b.data_bytes = b.raw_bytes;
    assert(still_hdr_check(&b, 64 + (uint64_t)b.raw_bytes) == 0);
    b = h; b.data_bytes = 0;
    assert(still_hdr_check(&b, 1 << 20) == -1);
    b = h; b.data_bytes = h.raw_bytes * 2;
    assert(still_hdr_check(&b, 1 << 30) == -1);               // a "compressed" size no codec produces
    b = h; b.hdr_bytes = 128;                                 // a later writer's longer header
    assert(still_hdr_check(&b, 128 + 1000) == 0);
    assert(still_hdr_check(&b, 64 + 1000) == -1);
    b = h; b.hdr_bytes = 32;
    assert(still_hdr_check(&b, 1 << 20) == -1);
    // nothing in the header depends on the kernel build: the same bytes every time
    struct still_hdr again;
    still_hdr_fill(&again, STILL_W, STILL_H_PX, STILL_CODEC_ZSTD, 1000, 0x1234, 1920, 1080, 1796000000);
    assert(!memcmp(&h, &again, sizeof h));
}

static void sum(void)
{
    assert(still_sum("", 0) == 2166136261u);
    assert(still_sum("a", 1) == 0xE40C292Cu);                 // FNV-1a test vector
    assert(still_sum("foobar", 6) == 0xBF9CF968u);
    uint8_t a[64], b[64];
    memset(a, 7, sizeof a); memcpy(b, a, sizeof b); b[40] ^= 1;
    assert(still_sum(a, sizeof a) != still_sum(b, sizeof b));
}

static void downscale(void)
{
    enum { SW = 1920, SH = 1080, K = SW / STILL_W };
    uint32_t *src = malloc((size_t)SW * SH * 4), *dst = malloc((size_t)STILL_W * STILL_H_PX * 4);
    assert(src && dst);
    // K x K blocks (K = 1920 / STILL_W, 2 today) of one colour each -> exactly that colour; alpha forced opaque
    for (unsigned y = 0; y < SH; y++)
        for (unsigned x = 0; x < SW; x++)
            src[y * SW + x] = (((x / K) & 255) << 16) | (((y / K) & 255) << 8) | ((x / K + y / K) & 255);
    still_downscale(src, SW, SH, SW * 4, dst, STILL_W, STILL_H_PX);
    for (unsigned y = 0; y < STILL_H_PX; y++)
        for (unsigned x = 0; x < STILL_W; x++)
            assert(dst[y * STILL_W + x] == (0xFF000000u | ((x & 255) << 16) | ((y & 255) << 8) | ((x + y) & 255)));
    // a black/white 1-pixel checker averages to mid grey (2 of 4 white in a 2x2 box; 4 or 5 of 9 in a 3x3)
    for (unsigned y = 0; y < SH; y++)
        for (unsigned x = 0; x < SW; x++) src[y * SW + x] = ((x ^ y) & 1) ? 0x00FFFFFF : 0;
    still_downscale(src, SW, SH, SW * 4, dst, STILL_W, STILL_H_PX);
    for (unsigned i = 0; i < STILL_W * STILL_H_PX; i++) {
        unsigned v = dst[i] & 255;
        assert((K == 2 ? v == 127 || v == 128 : v == 113 || v == 142) && dst[i] == (0xFF000000u | v << 16 | v << 8 | v));
    }
    // a source with row padding (stride > width * 4) reads the right pixels
    enum { PW = 12, PH = 6, PS = 64 };
    uint32_t pad[PH * PS / 4], out[4 * 2];
    memset(pad, 0xEE, sizeof pad);
    for (unsigned y = 0; y < PH; y++)
        for (unsigned x = 0; x < PW; x++) pad[y * (PS / 4) + x] = 0x00102030;
    still_downscale(pad, PW, PH, PS, out, 4, 2);
    for (unsigned i = 0; i < 8; i++) assert(out[i] == 0xFF102030u);
    // enlarging picks pixels and never reads outside the source
    uint32_t tiny[2 * 2] = { 0x00FF0000, 0x0000FF00, 0x000000FF, 0x00FFFFFF }, big[8 * 8];
    still_downscale(tiny, 2, 2, 8, big, 8, 8);
    assert(big[0] == 0xFFFF0000u && big[7] == 0xFF00FF00u && big[56] == 0xFF0000FFu && big[63] == 0xFFFFFFFFu);
    // nothing happens on empty input
    big[0] = 1;
    still_downscale(tiny, 0, 2, 8, big, 8, 8);
    still_downscale(0, 2, 2, 8, big, 8, 8);
    assert(big[0] == 1);
    free(src); free(dst);
}

int main(void)
{
    header();
    sum();
    downscale();
    puts("Still PASS: header rules (magic, version, sizes, truncation, longer header), checksum, box downscale, padded rows, enlarge");
    return 0;
}
