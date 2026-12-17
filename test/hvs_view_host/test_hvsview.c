// GPL-2.0-or-later. The view set's display-list maths (hvsview.c). The
// expected words are written out from the vc4 register layout (vc4_regs.h)
// rather than computed with the code under test. Agent D.
#include "hvsview.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define KERN 3072u
#define KNEAR (3072u + 11u)
#define VALID (1u << 30)
#define FMT   (7u | (2u << 13) | (1u << 12) | (1u << 11))   // RGBA8888, order ARGB, alpha + RGB expand
#define UNITY (1u << 15)
#define CTX   0xC0C0C0C0u

static struct app_plane_hw frame(void)       // a held 1920x1080 frame, as abi.c gives it
{
    return (struct app_plane_hw){ .addr = 0x08000000, .sw = 1920, .sh = 1080, .pitch = 7680,
                                  .x = 0, .y = 0, .dw = 1920, .dh = 1080, .a12 = 0xFFF };
}

static void scalers(void)
{
    // vc4_get_scaling_mode: PPF down to exactly 2/3
    assert(hvsview_mode(1920, 1920) == HVSV_PPF && hvsview_mode(1920, 3840) == HVSV_PPF);
    assert(hvsview_mode(1920, 1280) == HVSV_PPF && hvsview_mode(1920, 1279) == HVSV_TPZ);
    assert(hvsview_mode(1080, 720) == HVSV_PPF && hvsview_mode(1080, 719) == HVSV_TPZ);
    assert(hvsview_mode(256, 384) == HVSV_PPF);
    // vc4_write_ppf: scale 16.16 << 8, AGC, phase -1/2 pixel (7 bits)
    assert(hvsview_ppf(1920, 1920) == (0x40000000u | (0x10000u << 8) | 0x60u));
    assert(hvsview_ppf(320, 1600) == (0x40000000u | (0x3332u << 8) | 0x60u));    // 0.2, LSB cleared; remainder < one phase step
    assert(hvsview_ppf(1920, 1280) == (0x40000000u | (0x18000u << 8) | 0x60u));  // 1.5
    // vc4_write_tpz: scale 16.16 << 8, phase 0; recip = ~0 / scale
    uint32_t rc;
    assert(hvsview_tpz(1920, 384, &rc) == (0x50000u << 8) && rc == 0x3333);      // 5.0
    assert(hvsview_tpz(1080, 216, &rc) == (0x50000u << 8) && rc == 0x3333);
    assert(hvsview_tpz(1920, 960, &rc) == (0x20000u << 8) && rc == 0x7FFF);      // 2.0
    assert(hvsview_tpz(1920, 120, &rc) == (0x100000u << 8) && rc == 0x0FFF);     // 16.0: the limit, inside the 21-bit field
    assert((hvsview_tpz(1920, 120, &rc) & ~0x1FFFFF00u) == 0);
    // vc4_lbm_size (RGB), HVS5 words
    assert(hvsview_lbm_words(1920, 1600, HVSV_PPF, HVSV_PPF) == 7680);          // src 1920 * 16 bytes / 4
    assert(hvsview_lbm_words(1920, 384, HVSV_TPZ, HVSV_TPZ) == 768);            // dst 384 * 8 / 4
    assert(hvsview_lbm_words(1920, 384, HVSV_TPZ, HVSV_PPF) == 1536);           // dst 384 * 16 / 4
    assert(hvsview_lbm_words(1920, 1400, HVSV_PPF, HVSV_TPZ) == 3840);          // src 1920 * 8 / 4
    assert(hvsview_lbm_words(250, 250, HVSV_PPF, HVSV_PPF) == 1024);            // 1000 rounded up to 64
}

static void full_screen_is_unity(void)
{
    struct app_plane_hw f = frame();
    struct hvs_view_plane v[4];
    struct hvs_view_rect r = { 0, 0, 1920, 1080 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
    assert(v[0].unity && v[0].lbm_words == 0 && v[0].x == 0 && v[0].y == 0 && v[0].dw == 1920 && v[0].dh == 1080);
    uint32_t d[HVSV_PLANE_WORDS_MAX];
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 8);
    const uint32_t want[8] = { VALID | (8u << 24) | FMT | UNITY, 0, (1u << 30) | (0xFFFu << 4),
                               1920u | (1080u << 16), CTX, 0xC8000000u, CTX, 7680 };
    assert(!memcmp(d, want, sizeof want));
}

static void card_is_tpz(void)                // the dashboard's 384x216 shelf card
{
    struct app_plane_hw f = frame();
    struct hvs_view_plane v[4];
    struct hvs_view_rect r = { 120, 588, 384, 216 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
    assert(!v[0].unity && v[0].xmode == HVSV_TPZ && v[0].ymode == HVSV_TPZ && v[0].lbm == 40960 && v[0].lbm_words == 768);
    uint32_t d[HVSV_PLANE_WORDS_MAX];
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 15);
    const uint32_t want[15] = {
        VALID | (15u << 24) | FMT | (3u << 5) | (3u << 8),   // SCL0 = SCL1 = H_TPZ_V_TPZ
        120u | (588u << 16),                                 // position 0
        (1u << 30) | (0xFFFu << 4),                          // fixed alpha, opaque
        384u | (216u << 16),                                 // position 1: scaled size
        1920u | (1080u << 16),                               // position 2: source size
        CTX, 0xC8000000u, CTX, 7680,                         // context, pointer (bus), pointer context, pitch
        40960,                                               // LBM base
        0x50000u << 8, 0x3333,                               // H-TPZ scale 5.0, recip
        0x50000u << 8, 0x3333, CTX,                          // V-TPZ scale, recip, context
    };
    assert(!memcmp(d, want, sizeof want));
}

static void part_way_is_ppf(void)
{
    struct app_plane_hw f = frame();
    struct hvs_view_plane v[4];
    struct hvs_view_rect r = { 160, 90, 1600, 900 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
    assert(v[0].xmode == HVSV_PPF && v[0].ymode == HVSV_PPF && v[0].lbm_words == 7680);
    uint32_t d[HVSV_PLANE_WORDS_MAX];
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 17);
    // 1920/1600 = 1.2 = 0x13333 -> LSB cleared 0x13332; remainder 1600 * 1 >> 10 = 1, >> 1 = 0: phase -32
    uint32_t ppf = 0x40000000u | (0x13332u << 8) | 0x60u;
    const uint32_t want[17] = {
        VALID | (17u << 24) | FMT, 160u | (90u << 16), (1u << 30) | (0xFFFu << 4),
        1600u | (900u << 16), 1920u | (1080u << 16), CTX, 0xC8000000u, CTX, 7680, 40960,
        ppf, ppf, CTX, KERN, KERN, KERN, KERN,
    };
    assert(!memcmp(d, want, sizeof want));

    // one axis each way: wide and short. x 1920 -> 1400 PPF, y 1080 -> 500 TPZ
    r = (struct hvs_view_rect){ 100, 100, 1400, 500 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
    assert(v[0].xmode == HVSV_PPF && v[0].ymode == HVSV_TPZ && v[0].lbm_words == 3840);
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 18);
    assert(d[0] == (VALID | (18u << 24) | FMT | (2u << 5) | (2u << 8)));        // H_PPF_V_TPZ
    assert((d[10] >> 30) == 1 && d[11] == ((1080u << 16) / 500 << 8) && d[12] == (0xFFFFFFFFu / ((1080u << 16) / 500)) && d[13] == CTX);
    assert(d[14] == KERN && d[17] == KERN);
    // tall and narrow: x TPZ, y PPF. Order: V-PPF + context, then H-TPZ (2)
    r = (struct hvs_view_rect){ 0, 0, 600, 1000 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
    assert(v[0].xmode == HVSV_TPZ && v[0].ymode == HVSV_PPF && v[0].lbm_words == 2400 + 32);   // 600 * 16 / 4 = 2400 -> 2432
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 18);
    assert(d[0] == (VALID | (18u << 24) | FMT | (1u << 5) | (1u << 8)));        // H_TPZ_V_PPF
    assert((d[10] >> 30) == 1 && d[11] == CTX && d[12] == (0x33333u << 8) && d[13] == 0x5000 && d[14] == KERN);
}

static void alpha_and_formats(void)
{
    struct app_plane_hw f = frame();
    struct hvs_view_plane v[4];
    uint32_t d[HVSV_PLANE_WORDS_MAX];
    struct hvs_view_rect r = { 0, 0, 1920, 1080 };
    // a faded full-screen view is not unity (the unity path has no room for it in hvs.c either)
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 128, 0, 16384, v) == 1);
    assert(!v[0].unity && v[0].a12 == 0xFFF * 128 / 255);
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 17 && d[2] == ((1u << 30) | ((0xFFFu * 128 / 255) << 4)));
    // per-pixel alpha: mode 0, MIX only when the plane alpha is not full
    f.argb = 1;
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == 1);
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 8 && d[2] == (0xFFFu << 4));
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 100, 0, 16384, v) == 1);
    hvsview_words(d, &v[0], KERN, KNEAR);
    assert(d[2] == (((0xFFFu * 100 / 255) << 4) | (1u << 28)));
    // alpha 0: nothing to show, not an error
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 0, 0, 16384, v) == 0);
    // nearest-neighbour planes keep their kernel
    f = frame(); f.nearest = 1;
    r = (struct hvs_view_rect){ 0, 0, 1600, 900 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == 1);
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 17 && d[13] == KNEAR && d[16] == KNEAR);
}

static void emulator_set(void)
{
    // an emulator: a 256x224 frame pillarboxed to 1234x1080, and a full-screen ARGB overlay plane over it
    struct app_plane_hw in[2] = {
        { .addr = 0x09000000, .sw = 256, .sh = 224, .pitch = 1024, .x = 343, .y = 0, .dw = 1234, .dh = 1080, .a12 = 0xFFF, .nearest = 1 },
        { .addr = 0x0A000000, .sw = 1920, .sh = 1080, .pitch = 7680, .x = 0, .y = 0, .dw = 1920, .dh = 1080, .a12 = 0xFFF, .argb = 1 },
    };
    struct hvs_view_plane v[4];
    struct hvs_view_rect r = { 120, 588, 384, 216 };
    assert(hvsview_map(in, 2, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 2);
    // the pillarbox keeps its place inside the card: 343/1920 * 384 = 68, (343 + 1234)/1920 * 384 = 315
    assert(v[0].x == 120 + 68 && v[0].y == 588 && v[0].dw == 315 - 68 && v[0].dh == 216);
    assert(v[0].xmode == HVSV_PPF && v[0].ymode == HVSV_PPF);                  // 256 -> 247, 224 -> 216: a small shrink
    assert(v[0].lbm == 40960 && v[0].lbm_words == 1024 && v[1].lbm == 40960 + 1024);
    assert(v[1].x == 120 && v[1].dw == 384 && v[1].xmode == HVSV_TPZ && v[1].argb);
    uint32_t d[HVSV_PLANE_WORDS_MAX];
    assert(hvsview_words(d, &v[0], KERN, KNEAR) == 17 && d[13] == KNEAR);
    // at full size the emulator's frame is enlarged exactly as it was on screen
    r = (struct hvs_view_rect){ 0, 0, 1920, 1080 };
    assert(hvsview_map(in, 2, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 2);
    assert(v[0].x == 343 && v[0].dw == 1234 && v[0].dh == 1080 && !v[0].unity && v[1].unity);
    // two side-by-side planes still meet after scaling (edges are scaled, not widths)
    struct app_plane_hw halves[2] = {
        { .addr = 1 << 20, .sw = 961, .sh = 1080, .pitch = 3856, .x = 0, .y = 0, .dw = 961, .dh = 1080, .a12 = 0xFFF },
        { .addr = 2 << 20, .sw = 959, .sh = 1080, .pitch = 3856, .x = 961, .y = 0, .dw = 959, .dh = 1080, .a12 = 0xFFF },
    };
    for (uint32_t w = 300; w <= 1900; w += 7) {
        r = (struct hvs_view_rect){ 3, 0, w, w * 9 / 16 };
        assert(hvsview_map(halves, 2, 1920, 1080, &r, 1920, 1080, 255, 0, 1 << 20, v) == 2);
        assert(v[0].x == 3 && v[0].x + (int32_t)v[0].dw == v[1].x && v[1].x + (int32_t)v[1].dw == 3 + (int32_t)w);
    }
    // a sliver plane that becomes thinner than a pixel is left out, the rest stays
    struct app_plane_hw sliver[2] = { in[1], { .addr = 3 << 20, .sw = 2, .sh = 1080, .pitch = 16, .x = 100, .y = 0, .dw = 2, .dh = 1080, .a12 = 0xFFF } };
    r = (struct hvs_view_rect){ 0, 0, 384, 216 };
    assert(hvsview_map(sliver, 2, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == 1);
}

static void errors(void)
{
    struct app_plane_hw f = frame();
    struct hvs_view_plane v[4];
    struct hvs_view_rect r;
    r = (struct hvs_view_rect){ 0, 0, 0, 216 };       assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == HVSV_E_RECT);
    r = (struct hvs_view_rect){ -1, 0, 384, 216 };    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == HVSV_E_RECT);
    r = (struct hvs_view_rect){ 1600, 0, 384, 216 };  assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == HVSV_E_RECT);
    r = (struct hvs_view_rect){ 0, 900, 384, 216 };   assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == HVSV_E_RECT);
    assert(hvsview_map(&f, 1, 1920, 1080, 0, 1920, 1080, 255, 0, 16384, v) == HVSV_E_RECT);
    r = (struct hvs_view_rect){ 0, 0, 120, 68 };      assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == 1);            // exactly 1/16
    r = (struct hvs_view_rect){ 0, 0, 119, 68 };      assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == HVSV_E_SMALL);
    r = (struct hvs_view_rect){ 0, 0, 1600, 900 };    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 7679, v) == HVSV_E_LBM);
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 0, 7680, v) == 1);
    assert(hvsview_map(&f, 0, 1920, 1080, &r, 1920, 1080, 255, 0, 16384, v) == 0);
    // a rectangle on a larger output (a 2560x1080 TV, our screen centred): legal out to the output's edge
    r = (struct hvs_view_rect){ 320 + 1536, 864, 384, 216 };
    assert(hvsview_map(&f, 1, 1920, 1080, &r, 2560, 1080, 255, 0, 16384, v) == 1 && v[0].x == 1856);
}

// Every frame of a morph between the card and full screen: always legal,
// inside its rectangle, within the display-list and line-buffer budgets, and
// the scaler changes over exactly at 2/3.
static void whole_morph(void)
{
    struct app_plane_hw f = frame();
    const struct hvs_view_rect card = { 120, 588, 384, 216 }, full = { 0, 0, 1920, 1080 };
    int tpz = 0, ppf = 0, unity = 0;
    for (int i = 0; i <= 1000; i++) {
        struct hvs_view_rect r = {
            card.x + (full.x - card.x) * i / 1000, card.y + (full.y - card.y) * i / 1000,
            (uint32_t)((int)card.w + ((int)full.w - (int)card.w) * i / 1000), (uint32_t)((int)card.h + ((int)full.h - (int)card.h) * i / 1000) };
        struct hvs_view_plane v[4];
        assert(hvsview_map(&f, 1, 1920, 1080, &r, 1920, 1080, 255, 40960, 16384, v) == 1);
        assert(v[0].x == r.x && v[0].y == r.y && v[0].dw == r.w && v[0].dh == r.h);
        uint32_t d[HVSV_PLANE_WORDS_MAX + 1];
        d[HVSV_PLANE_WORDS_MAX] = 0xDEADBEEF;
        int n = hvsview_words(d, &v[0], KERN, KNEAR);
        assert(n >= 8 && n <= HVSV_PLANE_WORDS_MAX && d[HVSV_PLANE_WORDS_MAX] == 0xDEADBEEF);
        assert(((d[0] >> 24) & 0x3F) == (uint32_t)n);
        assert(v[0].lbm_words <= 16384 && (v[0].unity || v[0].lbm >= 40960));
        if (v[0].unity) { unity++; assert(i == 1000); }
        else {
            assert((v[0].xmode == HVSV_TPZ) == (3 * r.w < 2 * 1920) && (v[0].ymode == HVSV_TPZ) == (3 * r.h < 2 * 1080));
            if (v[0].xmode == HVSV_TPZ) tpz++; else ppf++;
        }
    }
    assert(tpz > 0 && ppf > 0 && unity == 1);
}

int main(void)
{
    struct hvs_view_rect fit;
    assert(hvsview_beside(1920,1080,640,&fit));
    assert(fit.x==0 && fit.y==180 && fit.w==1280 && fit.h==720);
    assert(!hvsview_beside(640,480,640,&fit));
    assert(!hvsview_beside(320,240,640,&fit));
    assert(!hvsview_beside(1920,1080,0,&fit));
    scalers();
    full_screen_is_unity();
    card_is_tpz();
    part_way_is_ppf();
    alpha_and_formats();
    emulator_set();
    errors();
    whole_morph();
    puts("HVS view PASS: PPF/TPZ choice and words, line buffers, unity/15/17/18-word planes, alpha, multi-plane mapping, limits, a full morph");
    return 0;
}
