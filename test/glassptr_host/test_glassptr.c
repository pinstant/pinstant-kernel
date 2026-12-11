// Host test of src/kernel/glassptr.c: renders the glass pointer over light,
// dark and busy backgrounds and mid-swipe, checks the tip stays on the
// hotspot, and writes PPMs (run.sh turns them into PNGs).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "glassptr.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define BW 360
#define BH 240
static uint32_t bgimg[BH][BW];
static struct glassptr G;

static uint32_t rgb(int r, int g, int b) { return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b; }

static void scene(int kind)
{
    for (int y = 0; y < BH; y++)
        for (int x = 0; x < BW; x++) {
            uint32_t c;
            if (kind == 0) {                       // light: a pale page with dark "text" bars
                c = rgb(244, 242, 236);
                if ((y / 14) % 2 == 1 && (x / 9) % 7 != 6 && x > 20 && x < BW - 20 && (y % 14) > 3) c = rgb(40, 44, 52);
            } else if (kind == 1) {                // dark: the dashboard's deep purple with a pink button
                int t = y * 40 / BH;
                c = rgb(18 + t / 2, 10 + t / 4, 28 + t);
                if (x > 150 && x < 300 && y > 90 && y < 150) c = rgb(200, 40, 100);
            } else {                               // busy: checker + rainbow stripes
                static const uint32_t st[] = { 0xFFD400, 0xFF5A4A, 0xB45AD8, 0x4682B4, 0x00BFFF, 0x3CB371 };
                c = ((x / 40 + y / 40) & 1) ? 0x000000 : 0xFFFFFF;
                if (x > BW / 2) c = st[(x / 24) % 6];
            }
            bgimg[y][x] = c;
        }
}

static void put(const char *path, int px, int py)
{
    // capture under the pointer (clamped at the image edge), render, blend, write
    int cx, cy, cw, ch;
    gp_cap_rect(&G, px, py, &cx, &cy, &cw, &ch);
    static uint32_t cap[GP_CAP_MAX * GP_CAP_MAX];
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            int sx = cx + x, sy = cy + y;
            sx = sx < 0 ? 0 : sx >= BW ? BW - 1 : sx; sy = sy < 0 ? 0 : sy >= BH ? BH - 1 : sy;
            cap[y * cw + x] = bgimg[sy][sx];
        }
    gp_render(&G, cap, cw, ch);
    static uint8_t out[BH][BW][3];
    for (int y = 0; y < BH; y++) for (int x = 0; x < BW; x++) {
        uint32_t c = bgimg[y][x];
        out[y][x][0] = c >> 16; out[y][x][1] = c >> 8; out[y][x][2] = c;
    }
    int ox = px - G.hx - G.margin, oy = py - G.hy - G.margin;
    for (int y = 0; y < G.H; y++) for (int x = 0; x < G.W; x++) {
        int X = ox + x, Y = oy + y;
        if (X < 0 || Y < 0 || X >= BW || Y >= BH) continue;
        uint32_t p = G.frame[y * G.W + x];
        int a = p >> 24;
        for (int c = 0; c < 3; c++) {
            int f = (p >> (16 - 8 * c)) & 255;
            out[Y][X][c] = (uint8_t)((f * a + out[Y][X][c] * (255 - a)) / 255);
        }
    }
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6 %d %d 255\n", BW, BH);
    fwrite(out, 1, sizeof out, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    struct gp_style st;
    gp_style_default(&st);
    gp_init(&G, &st);
    printf("glassptr: arrow %dx%d, frame %dx%d, %d glass px, refraction reach %d\n", G.sw, G.sh, G.W, G.H, G.ng, G.max_off);
    CHECK(G.W <= GP_MAX_W && G.H <= GP_MAX_W && G.ng > 500);
    char p[512];
    const char *names[] = { "light", "dark", "busy" };
    for (int k = 0; k < 3; k++) {
        scene(k);
        snprintf(p, sizeof p, "%s/glass_%s.ppm", dir, names[k]);
        put(p, 150, 80);
        // the tip: drawn, on the hotspot
        CHECK((G.frame[(G.margin + G.hy + 2) * G.W + G.margin + G.hx + 1] >> 24) > 100);
    }
    // mid-swipe: moving right fast; the body lags left, the tip stays put
    scene(2);
    float x = 60;
    for (int i = 0; i < 10; i++) { x += 26; gp_step(&G, x, 80, 1 / 60.0f); }   // ~1600 px/s for 1/6 s (near the spring's first peak)
    printf("glassptr: mid-swipe bend %.1f px (max %.1f)\n", G.bend_x, G.max_bend);
    CHECK(G.bend_x < -3);
    uint32_t tip = G.frame[(G.margin + G.hy + 2) * G.W + G.margin + G.hx + 1];
    snprintf(p, sizeof p, "%s/glass_swipe.ppm", dir);
    put(p, (int)x, 80);
    CHECK((G.frame[(G.margin + G.hy + 2) * G.W + G.margin + G.hx + 1] >> 24) > 100);
    (void)tip;
    // settles: no motion -> the spring returns to rest
    for (int i = 0; i < 240; i++) gp_step(&G, x, 80, 1 / 60.0f);
    CHECK(G.bend_x == 0 && G.bend_y == 0 && !gp_moving(&G));
    // frosted-only fallback renders
    gp_render(&G, 0, 0, 0);
    CHECK((G.frame[(G.margin + G.hy + 8) * G.W + G.margin + G.hx + 2] >> 24) > 50);
    // host cost (indicative only; the Pi number is what counts)
    int cx, cy, cw, ch;
    gp_cap_rect(&G, 150, 80, &cx, &cy, &cw, &ch);
    static uint32_t cap[GP_CAP_MAX * GP_CAP_MAX];
    for (int i = 0; i < cw * ch; i++) cap[i] = (uint32_t)rand();
    G.bend_x = -12; G.bend_y = 3;
    clock_t t0 = clock();
    for (int i = 0; i < 200; i++) gp_render(&G, cap, cw, ch);
    printf("glassptr: host %.3f ms per bent frame (capture %dx%d)\n", (double)(clock() - t0) * 1000 / CLOCKS_PER_SEC / 200, cw, ch);
    if (fails) { printf("glassptr: %d failure(s)\n", fails); return 1; }
    printf("glassptr: all passed\n");
    return 0;
}
