// test_mdg.c - pgl mini (src/kernel/mdg.c) against the CPU drawing kit:
// every primitive drawn both ways must give the same picture (the GPU path
// through test/mdg/mdg_soft.c, the reference of what the V3D is handed);
// plus the fallbacks (busy, timeout, failure, atlas overflow) and batching.
// Writes build/mdg_*.ppm. GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sysui_draw.h"
#include "mdg.h"
#include "../ui/ui_atlas.h"

extern int mdg_soft_fail;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

#define W 640
#define H 480
static uint32_t cpu[W * H];

static void ppm(const char *name, const uint32_t *px)
{
    char path[128];
    snprintf(path, sizeof path, "build/mdg_%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) { unsigned char o[3] = { px[i] >> 16, px[i] >> 8, px[i] }; fwrite(o, 1, 3, f); }
    fclose(f);
}

// Draw scene both ways; compare. tol: per channel (3: the CPU blends with
// >> 8, the GPU in exact unorm, so blended pixels differ by a step or two;
// any geometry or texture mistake is far more); allow: pixels over tol.
static void both(const char *name, void (*scene)(struct surf *), int tol, int allow)
{
    struct surf s = { cpu, W, H, W };
    memset(cpu, 0, sizeof cpu);
    scene(&s);
    static struct mdg_rec rec;
    int st = mdg_begin(&rec, W, H);
    CHECK(st == MDG_OK, "%s: begin %d", name, st);
    if (st) return;
    struct surf g = { su_gpu_px, W, H, W };
    su_gpu_rec = &rec;
    scene(&g);
    unsigned quads = rec.quads, nb = (unsigned)rec.nb;
    const uint32_t *gpu = mdg_end(&rec, &st);
    CHECK(gpu && st == MDG_OK, "%s: end %s", name, mdg_status_name(st));
    if (!gpu) return;
    int over = 0, maxd = 0;
    double sum = 0;
    for (int i = 0; i < W * H; i++) {
        int d = 0;
        for (int k = 0; k < 24; k += 8) {
            int e = abs((int)(cpu[i] >> k & 255) - (int)(gpu[i] >> k & 255));
            if (e > d) d = e;
        }
        sum += d;
        if (d > maxd) maxd = d;
        if (d > tol) over++;
    }
    char n2[64];
    ppm(name, cpu);
    snprintf(n2, sizeof n2, "%s_gpu", name);
    ppm(n2, gpu);
    printf("  %-14s quads %4u draws %3u  max diff %3d  mean %.3f  over %d: %d\n", name, quads, nb, maxd, sum / (W * H), tol, over);
    CHECK(over <= allow, "%s: %d pixels differ by more than %d (max %d)", name, over, tol, maxd);
}

static void s_fills(struct surf *s)
{
    su_fill(s, 0, 0, W, H, 0x17141C);
    su_fill(s, 10, 10, 100, 50, 0xA32258);
    su_fill(s, -20, 300, 80, 80, 0x48C78E);      // clipped by the surface
    su_fill(s, 600, 440, 100, 100, 0xF2B84B);
    su_dim(s, 0x0D0B10, 170);
}
static void s_rrects(struct surf *s)
{
    su_fill(s, 0, 0, W, H, 0x25212B);
    int y = 10;
    for (int r = 0; r <= 40; r += 4) {
        su_rrect(s, 10 + r * 13, y, 40 + r, 30 + r, r, 0xC55A81);
        su_rrect(s, 10 + r * 13, y + 120, 47, 33, r, 0xFFFFFF);   // radius clamped to h/2, w/2
    }
    su_rrect_grad(s, 20, 260, 560, 72, 16, 0xC55A81, 0x691536);
    su_rrect_grad(s, 40, 360, 48, 48, 24, 0xC55A81, 0x691536);   // the avatar
    su_focus_ring(s, 200, 380, 300, 60, 16, 0x25212B);
    su_rrect(s, 200, 380, 300, 60, 16, 0x39333F);
}
static void s_text(struct surf *s)
{
    su_fill(s, 0, 0, W, H, 0x17141C);
    su_text(s, &sysui_f_title, 40, 30, "Mini-dash on the GPU", 0xFFFFFF, 0);
    su_text(s, &sysui_f_body, 40, 90, "The quick brown fox jumps over the lazy dog \xC2\xB7 0123456789", 0xB8B2C0, 600);
    su_text(s, &sysui_f_small, 40, 140, "Small print, cut short because it is far too long to fit the box", 0xC55A81, 400);
    su_para(s, &sysui_f_body, 40, 190, 560, 34, "A paragraph wraps at word boundaries across the panel, as the Wi-Fi page's notes do.", 0xFFFFFF);
    for (int i = 0; i < 12; i++) su_icon(s, i, 40 + i * 40, 330, 0xFFFFFF);
    su_signal(s, 40, 390, -60, 0xFFFFFF, 0x4A4351);
    su_lock(s, 80, 390, 0xFFFFFF);
    su_chevron(s, 110, 392, 0xB8B2C0);
    su_spinner(s, 160, 400, 12, 300, 0xC55A81);
}
static uint32_t art[96 * 80];
static void s_image(struct surf *s)
{
    su_fill(s, 0, 0, W, H, 0x25212B);
    struct su_img k;
    su_img_begin(&k, s, 30, 30, 64, 64);           // a round-cornered image with alpha
    for (int j = 0; j < 64; j++)
        for (int i = 0; i < 64; i++) {
            int dx = i - 32, dy = j - 32;
            unsigned a = dx * dx + dy * dy < 30 * 30 ? 255 : dx * dx + dy * dy < 32 * 32 ? 128 : 0;
            su_img_put(&k, i, j, (uint32_t)a << 24 | (uint32_t)(i * 4) << 16 | (uint32_t)(j * 4) << 8 | 0x80);
        }
    su_img_end(&k);
    struct su_cov c;
    su_cov_begin(&c, s, 120, 30, 50, 40, 0xF06464);  // a coverage shape
    for (int j = 0; j < 40; j++) for (int i = 0; i < 50; i++) su_cov_put(&c, i, j, (unsigned)((i * j) & 255));
    su_cov_end(&c);
}
// The glass backdrop: the small copy scaled up (CPU: sg_upscale-like full copy given; GPU: scales the small).
#include "sysui_glass.h"
static uint32_t glass_full[W * H];
static void s_glass(struct surf *s)
{
    su_backdrop(s, glass_full, art, 96, 80, 4, 80);
    su_rrect(s, 40, 150, 560, 72, 16, 0x39333F);
}

static void scene_many(struct surf *s)          // a long frame: more glyphs than one batch run
{
    su_fill(s, 0, 0, W, H, 0x17141C);
    for (int y = 0; y < 14; y++) {
        su_rrect(s, 20, 10 + y * 33, 600, 30, 8, y & 1 ? 0x25212B : 0x39333F);
        su_text(s, &sysui_f_small, 30, 14 + y * 33, "Row of text over a rounded row, again and again", 0xFFFFFF, 610);
    }
}

int main(void)
{
    sysui_fonts_init();
    CHECK(mdg_init() == 0, "init");
    both("fills", s_fills, 3, 0);
    both("rrects", s_rrects, 3, 0);
    both("text", s_text, 3, 0);
    both("image", s_image, 3, 0);
    for (int j = 0; j < 80; j++)
        for (int i = 0; i < 96; i++) art[j * 96 + i] = (uint32_t)(i * 2 + 20) << 16 | (uint32_t)(j * 3) << 8 | (uint32_t)((i ^ j) & 255);
    sg_upscale(art, 96, 80, 4, 80, glass_full, W, H, W);
    both("glass", s_glass, 3, 0);
    both("many", scene_many, 3, 0);

    // batching: text over a solid row stays in the mask atlas: one draw for the lot
    static struct mdg_rec rec;
    CHECK(mdg_begin(&rec, W, H) == MDG_OK, "begin");
    struct surf g = { su_gpu_px, W, H, W };
    su_gpu_rec = &rec;
    scene_many(&g);
    CHECK(rec.nb == 1, "a frame of rows and text is one draw (got %d)", rec.nb);
    int st;
    mdg_end(&rec, &st);

    // a smaller surface (a list clipped to its bottom) starts a new draw with its clip
    CHECK(mdg_begin(&rec, W, H) == MDG_OK, "begin 2");
    su_fill(&g, 0, 0, W, H, 0);
    struct surf list = g; list.h = 200;
    su_fill(&list, 0, 150, W, 100, 0xFFFFFF);
    CHECK(rec.nb == 2 && rec.b[1].ch == 200, "clip: a second draw clipped to 200 (nb %d)", rec.nb);
    mdg_end(&rec, &st);

    // fallbacks: a failed job, a job over budget (then busy until it ends)
    mdg_soft_fail = 1;
    CHECK(mdg_begin(&rec, W, H) == MDG_OK, "begin 3");
    su_fill(&g, 0, 0, W, H, 0);
    CHECK(!mdg_end(&rec, &st) && st == MDG_FAILED, "a failed job: no frame, FAILED (%s)", mdg_status_name(st));
    mdg_soft_fail = 2;
    CHECK(mdg_begin(&rec, W, H) == MDG_OK, "begin 4");
    su_fill(&g, 0, 0, W, H, 0);
    CHECK(!mdg_end(&rec, &st) && st == MDG_TIMEOUT, "over budget: TIMEOUT (%s)", mdg_status_name(st));
    CHECK(mdg_begin(&rec, W, H) == MDG_BUSY, "then busy while it runs");
    CHECK(mdg_begin(&rec, W, H) == MDG_BUSY, "still busy");
    CHECK(mdg_begin(&rec, W, H) == MDG_OK, "then free again");
    mdg_end(&rec, &st);
    // three failures in a row: off until reboot
    for (int i = 0; i < 3; i++) { mdg_soft_fail = 1; mdg_begin(&rec, W, H); mdg_end(&rec, &st); }
    CHECK(mdg_begin(&rec, W, H) == MDG_OFF, "off after three failed jobs");
    struct mdg_stats ms;
    mdg_get_stats(&ms);
    printf("  stats: gpu %u cpu %u busy %u timeouts %u failures %u full %u\n", ms.frames, ms.cpu_frames, ms.busy, ms.timeouts, ms.failures, ms.full);
    printf(fails ? "mdg: %d FAILED\n" : "mdg: all passed\n", fails);
    return fails != 0;
}
