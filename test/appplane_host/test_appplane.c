// test_appplane.c - host test of src/kernel/appplane.c. GPL-2.0-or-later. Agent A.
#include <stdio.h>
#include <string.h>
#include "appplane.h"

static int runs, fails;
#define CHECK(a, b) do { long long _a = (long long)(a), _b = (long long)(b); runs++; \
    if (_a != _b) { fails++; printf("FAIL %s:%d %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#define SW 1920
#define SH 1080
static struct app_bo bo[4];
static struct pin_plane pl[4];
static struct app_plane_set s;

static struct pin_plane rgb(uint32_t h, uint32_t fmt, uint32_t w, uint32_t hh)
{
    struct pin_plane p;
    memset(&p, 0, sizeof p);
    p.bo_handle = h; p.format = fmt; p.pitch = w * 4; p.src_w = w; p.src_h = hh; p.alpha = 255;
    return p;
}
static int build(uint32_t n) { return appplane_build(pl, n, bo, SW, SH, APP_PLANES_MAX, 1, &s); }

int main(void)
{
    for (int i = 0; i < 4; i++) { bo[i].addr = 0x10000000ull * (i + 1); bo[i].size = 16u << 20; bo[i].ok = 1; }

    // Pintube: 640x360 video scaled to the screen, 1080p ARGB controls at unity above it
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 640, 360);
    pl[0].dst_w = SW; pl[0].dst_h = SH;
    pl[1] = rgb(2, PIN_FMT_ARGB8888, SW, SH);
    pl[1].dst_w = SW; pl[1].dst_h = SH;
    CHECK(build(2), 0);
    CHECK(s.n, 2); CHECK(s.yuv, -1);
    CHECK(s.p[0].scaled, 1); CHECK(s.p[0].lbm, 0); CHECK(s.p[0].dw, SW); CHECK(s.p[0].sw, 640); CHECK(s.p[0].argb, 0);
    CHECK(s.p[1].scaled, 0); CHECK(s.p[1].argb, 1); CHECK(s.p[1].a12, 0xFFF); CHECK(s.p[1].addr, bo[1].addr);
    CHECK(s.lbm_used, 2560);

    // later: 1280x720 video, still fits with a scaled 1920-wide plane
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 1280, 720);
    pl[1].src_w = 960; pl[1].src_h = 540; pl[1].pitch = 960 * 4;           // half-res controls, scaled x2
    CHECK(build(2), 0);
    CHECK(s.lbm_used, 5120 + 3840); CHECK(s.p[1].lbm, 5120);

    // dst 0,0: fitted keeping aspect (4:3 -> pillarbox)
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 320, 240);
    CHECK(build(1), 0);
    CHECK(s.p[0].x, 240); CHECK(s.p[0].y, 0); CHECK(s.p[0].dw, 1440); CHECK(s.p[0].dh, 1080);

    // BO offset, pitch wider than the picture, plane alpha, nearest filter
    pl[0] = rgb(1, PIN_FMT_ARGB8888, 400, 100);
    pl[0].pitch = 4096; pl[0].bo_offset = 8192; pl[0].alpha = 128; pl[0].filter = PIN_FILTER_NEAREST;
    pl[0].dst_x = 100; pl[0].dst_y = 900; pl[0].dst_w = 400; pl[0].dst_h = 100;
    CHECK(build(1), 0);
    CHECK(s.p[0].addr, bo[0].addr + 8192); CHECK(s.p[0].pitch, 4096); CHECK(s.p[0].a12, 128 * 0xFFF / 255);
    CHECK(s.p[0].nearest, 1); CHECK(s.p[0].scaled, 0); CHECK(s.p[0].x, 100); CHECK(s.p[0].y, 900);

    // partly off screen (left and top): source cropped to match, unity stays exact
    pl[0].dst_x = -50; pl[0].dst_y = -10;
    CHECK(build(1), 0);
    CHECK(s.p[0].x, 0); CHECK(s.p[0].y, 0); CHECK(s.p[0].dw, 350); CHECK(s.p[0].dh, 90);
    CHECK(s.p[0].sw, 350); CHECK(s.p[0].sh, 90); CHECK(s.p[0].scaled, 0);
    CHECK(s.p[0].addr, bo[0].addr + 8192 + 10 * 4096 + 50 * 4);
    // right / bottom
    pl[0].dst_x = SW - 100; pl[0].dst_y = SH - 40;
    CHECK(build(1), 0);
    CHECK(s.p[0].dw, 100); CHECK(s.p[0].dh, 40); CHECK(s.p[0].sw, 100); CHECK(s.p[0].sh, 40);
    // scaled x2 and cut at the left: source start in whole pixels
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 100, 100);
    pl[0].dst_x = -51; pl[0].dst_y = 0; pl[0].dst_w = 200; pl[0].dst_h = 200;
    CHECK(build(1), 0);
    CHECK(s.p[0].x, 0); CHECK(s.p[0].dw, 149); CHECK(s.p[0].sw, 75); CHECK(s.p[0].addr, bo[0].addr + 25 * 4);
    // entirely off screen, or alpha 0: valid, nothing shown
    pl[0].dst_x = SW; CHECK(build(1), 0); CHECK(s.n, 0);
    pl[0].dst_x = -200; CHECK(build(1), 0); CHECK(s.n, 0);
    pl[0].dst_x = 0; pl[0].alpha = 0; CHECK(build(1), 0); CHECK(s.n, 0);
    // a disabled plane in the middle is skipped
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 64, 64); pl[1].bo_handle = 0; pl[2] = rgb(3, PIN_FMT_ARGB8888, 64, 64);
    CHECK(build(3), 0); CHECK(s.n, 2); CHECK(s.p[1].argb, 1);

    // ---- what is refused
    pl[0] = rgb(1, PIN_FMT_XRGB8888, 640, 360); pl[1] = rgb(2, PIN_FMT_ARGB8888, SW, SH);
    CHECK(appplane_build(pl, 5, bo, SW, SH, 4, 1, &s), PIN_E_INVAL);          // > 4 in the array
    CHECK(appplane_build(pl, 2, bo, SW, SH, 1, 1, &s), PIN_E_INVAL);          // firmware framebuffer: 1 plane
    CHECK(appplane_build(pl, 1, bo, SW, SH, 1, 1, &s), 0);
    CHECK(appplane_build(0, 1, bo, SW, SH, 4, 1, &s), PIN_E_INVAL);
    bo[1].ok = 0; CHECK(build(2), PIN_E_BADF); bo[1].ok = 1;
    pl[1].format = PIN_FMT_RGB565; CHECK(build(2), PIN_E_INVAL); pl[1].format = PIN_FMT_ARGB8888;
    pl[1].src_w = 0; CHECK(build(2), PIN_E_INVAL); pl[1].src_w = SW;
    pl[1].src_h = 4097; CHECK(build(2), PIN_E_INVAL); pl[1].src_h = SH;
    pl[1].pitch = SW * 4 - 4; CHECK(build(2), PIN_E_INVAL); pl[1].pitch = SW * 4;
    pl[1].pitch = SW * 4 + 2; CHECK(build(2), PIN_E_INVAL); pl[1].pitch = SW * 4;
    pl[1].bo_offset = 2; CHECK(build(2), PIN_E_INVAL);
    // range: the last row's end must be inside the BO, exactly
    pl[1].bo_offset = 0; bo[1].size = (uint64_t)SW * 4 * SH; CHECK(build(2), 0);
    bo[1].size -= 4; CHECK(build(2), PIN_E_INVAL);
    pl[1].bo_offset = 4; bo[1].size += 4; CHECK(build(2), PIN_E_INVAL);
    pl[1].bo_offset = 0xFFFFFFFCu; CHECK(build(2), PIN_E_INVAL);         // no 32-bit wrap
    pl[1].bo_offset = 0; bo[1].size = 16u << 20;
    pl[1].alpha = 256; CHECK(build(2), PIN_E_INVAL); pl[1].alpha = 255;
    pl[1].filter = 3; CHECK(build(2), PIN_E_INVAL); pl[1].filter = 0;
    pl[1].dst_w = 100; pl[1].dst_h = 0; CHECK(build(2), PIN_E_INVAL);
    pl[1].dst_w = 20000; pl[1].dst_h = 100; CHECK(build(2), PIN_E_INVAL);
    pl[1].dst_w = 0; pl[1].dst_x = -20000; CHECK(build(2), PIN_E_INVAL); pl[1].dst_x = 0;
    // shrinking below 2/3: the PPF scaler can't
    pl[1].dst_w = SW * 2 / 3 - 1; pl[1].dst_h = SH; CHECK(build(2), PIN_E_INVAL);
    pl[1].dst_w = SW * 2 / 3; CHECK(build(2), 0);
    pl[1].dst_w = SW; pl[1].dst_h = SH;
    // line buffer budget: four 1920-wide scaled planes don't fit (4 x 7680 > 24576)
    for (int i = 0; i < 4; i++) { pl[i] = rgb((uint32_t)i + 1, PIN_FMT_XRGB8888, SW, SH); pl[i].dst_w = SW - 2; pl[i].dst_h = SH; }
    CHECK(build(3), 0); CHECK(s.lbm_used, 3 * 7680);
    CHECK(build(4), PIN_E_NOMEM);
    // ... the same at unity need none
    for (int i = 0; i < 4; i++) pl[i].dst_w = SW;
    CHECK(build(4), 0); CHECK(s.lbm_used, 0); CHECK(s.n, 4);

    // NV12: only as the bottom plane, only when the decoder path exists
    pl[0] = rgb(1, PIN_FMT_NV12_SAND128, 1280, 720); pl[1] = rgb(2, PIN_FMT_ARGB8888, SW, SH);
    CHECK(build(2), 0); CHECK(s.yuv, 0); CHECK(s.n, 1); CHECK(s.yuv_w, SW); CHECK(s.yuv_h, SH); CHECK(s.yuv_x, 0);
    pl[0].bo_handle = 0; pl[1] = rgb(1, PIN_FMT_NV12_SAND128, 720, 576);
    CHECK(build(2), 0); CHECK(s.yuv, 1); CHECK(s.yuv_w, 1350); CHECK(s.yuv_x, 285);   // the first enabled one
    pl[0] = rgb(1, PIN_FMT_ARGB8888, 64, 64);
    CHECK(build(2), PIN_E_INVAL);                                       // NV12 above an RGB plane
    pl[0] = rgb(1, PIN_FMT_NV12_SAND128, 1280, 720);
    CHECK(build(2), PIN_E_INVAL);                                       // two NV12
    pl[1] = rgb(2, PIN_FMT_ARGB8888, 64, 64);
    CHECK(appplane_build(pl, 2, bo, SW, SH, 4, 0, &s), PIN_E_INVAL);    // no decoder in this kernel

    printf("appplane: %d checks, %d failed\n", runs, fails);
    return fails != 0;
}
