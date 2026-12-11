// Host test of the viewer's JPEG encoder (src/net/jpegenc.c): table sanity,
// slice-by-slice encode of a synthetic frame, timing. test/view/build.sh
// decodes the output with Python/PIL and checks the PSNR.
#include "jpegenc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static double now_s(void) { return (double)clock() / CLOCKS_PER_SEC; }

int main(int argc, char **argv)
{
    int W = 960, H = 540;
    uint32_t *px = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t r = (uint32_t)(x * 255 / W), g = (uint32_t)(y * 255 / H), b = ((x / 40 + y / 40) & 1) ? 230 : 30;
            if (y > 200 && y < 260 && x > 100 && x < 860 && ((x / 3 + y / 5) % 7 == 0)) r = g = b = 255;   // "text"
            px[(size_t)y * W + x] = r << 16 | g << 8 | b;
        }
    static uint8_t out[2 << 20];
    struct jpe e;
    int q = argc > 1 ? atoi(argv[1]) : 75;
    CHECK(jpe_begin(&e, px, W, H, W, q, out, sizeof out) == 0, "begin");
    int r, calls = 0;
    while ((r = jpe_rows(&e, 4)) == 0) calls++;
    CHECK(r == 1, "encoded (%d)", r);
    CHECK(calls == (H + 15) / 16 / 4, "sliced in %d calls", calls);
    FILE *f = fopen(argc > 2 ? argv[2] : "jpeg_test.jpg", "wb");
    fwrite(out, 1, e.len, f);
    fclose(f);
    // overflow is reported, not written past
    struct jpe e2;
    static uint8_t small[3000];
    jpe_begin(&e2, px, W, H, W, q, small, sizeof small);
    while ((r = jpe_rows(&e2, 8)) == 0) ;
    CHECK(r == -1 && e2.len <= sizeof small, "overflow reported (%d, %u)", r, e2.len);
    // timing
    double t0 = now_s();
    int n = 20;
    for (int i = 0; i < n; i++) { jpe_begin(&e2, px, W, H, W, q, out, sizeof out); while (!jpe_rows(&e2, 64)) ; }
    double ms = (now_s() - t0) * 1000 / n;
    printf("jpeg_test: %dx%d q%d -> %u bytes, %.2f ms/frame on this host\n", W, H, q, e.len, ms);
    printf(fails ? "jpeg_test: %d FAILED\n" : "jpeg_test: all passed\n", fails);
    return fails != 0;
}
