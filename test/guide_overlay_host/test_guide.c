// test_guide.c - host test of the guide overlay: production guide_text.c and
// guide_ov.c (with the mini-dash drawing kit) against a fake HVS and a fake
// "game in front". Writes guide.ppm (the panel over a grey picture) when
// given a path. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "guide_text.h"
#include "guide_ov.h"
#include "gamepad.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- fakes -------------------------------------------------------------------
static const void *ov_buf; static unsigned ov_w, ov_h; static int ov_x, ov_y, ov_argb, ov_sets;
void hvs_set_overlay(int i, const void *buf, unsigned w, unsigned h, unsigned pitch, int x, int y)
{ (void)pitch; if (i != GUIDE_OV_SLOT) return; ov_buf = buf; ov_w = w; ov_h = h; ov_x = x; ov_y = y; ov_sets++; }
void hvs_set_overlay_argb(int i, int on) { if (i == GUIDE_OV_SLOT) ov_argb = on; }
int hvs_overlay_rect(int i, int *x, int *y, unsigned *w, unsigned *h) { (void)i; (void)x; (void)y; (void)w; (void)h; return 0; }
void hvs_screen_size(unsigned *w, unsigned *h) { *w = 1920; *h = 1080; }
void dcache_clean_range(const void *p, unsigned long n) { (void)p; (void)n; }
static int front_on = 1; static const char *front_id = "org.test.kart";
int guide_src_front(char *id, size_t cap) { if (!front_on) return 0; snprintf(id, cap, "%s", front_id); return 1; }

struct guest_theme;
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t) { (void)mode; (void)accent; (void)t; abort(); }

static int w_fixed(const char *s, int n) { (void)s; return n * 10; }   // 10 px a glyph

static void text_model(void)
{
    static const char t[] = "# One\nhello world this is a long line\n\n## Sub\nx\n# Two\ny\n# Three";
    static uint32_t off[16];
    struct guide_text g = { t, (uint32_t)strlen(t), off, 0 };
    g.n = guide_index(t, g.len, off, 16);
    CHECK(g.n == 8);
    const char *s; int n;
    CHECK(guide_line(&g, 0, &s, &n) == GT_SECTION && n == 3 && !strncmp(s, "One", 3));
    CHECK(guide_line(&g, 3, &s, &n) == GT_SUB && n == 3);
    CHECK(guide_line(&g, 2, &s, &n) == GT_TEXT && n == 0);
    int st[GUIDE_ROWS_MAX], ln[GUIDE_ROWS_MAX];
    int r = guide_wrap(&g, 1, 120, w_fixed, st, ln);       // 12 glyphs a row
    CHECK(r == 3);
    CHECK(st[0] == 0 && ln[0] == 11);                      // "hello world"
    guide_line(&g, 1, &s, &n);
    CHECK(!strncmp(s + st[1], "this is a", 9) && ln[1] == 9);
    CHECK(guide_wrap(&g, 2, 120, w_fixed, st, ln) == 1 && ln[0] == 0);
    struct guide_pos p = { 0, 0 };
    guide_scroll(&g, &p, 2, 120, w_fixed);                 // past "One", into line 1 row 1
    CHECK(p.line == 1 && p.row == 1);
    guide_scroll(&g, &p, -5, 120, w_fixed);
    CHECK(p.line == 0 && p.row == 0);
    guide_scroll(&g, &p, 100, 120, w_fixed);
    CHECK(p.line == 7 && p.row == 0);                      // clamped at the last line
    CHECK(guide_section(&g, 0, 1) == 5 && guide_section(&g, 5, 1) == 7 && guide_section(&g, 7, 1) == 7);
    CHECK(guide_section(&g, 6, -1) == 5 && guide_section(&g, 5, -1) == 0);
    int idx, cnt;
    CHECK(guide_section_of(&g, 6, &idx, &cnt) == 5 && idx == 1 && cnt == 3);
}

static void combos(void)
{
    struct guide_keys k; memset(&k, 0, sizeof k);
    uint32_t c[GC_COUNT] = { 0 };
    uint32_t SEL = 1u << PAD_BACK, UP = 1u << PAD_UP, A = 1u << PAD_A, Y = 1u << PAD_Y, R = 1u << PAD_RIGHT;
    CHECK(guide_keys_filter(&k, 0, UP, 1, 1, c) == UP && !c[GC_UP]);          // plain Up: the game's
    CHECK(guide_keys_filter(&k, 0, 0, 1, 1, c) == 0);
    CHECK(guide_keys_filter(&k, 0, SEL, 1, 1, c) == SEL);                      // Select still reaches the game
    CHECK(guide_keys_filter(&k, 0, SEL | UP, 1, 1, c) == SEL && c[GC_UP] == 1); // the combo doesn't
    CHECK(guide_keys_filter(&k, 0, UP, 1, 1, c) == 0);                         // Select let go first: Up stays ours
    CHECK(guide_keys_filter(&k, 0, 0, 1, 1, c) == 0);
    CHECK(guide_keys_filter(&k, 0, UP, 1, 1, c) == UP);                        // a fresh press is the game's again
    CHECK(guide_keys_filter(&k, 0, SEL | UP | A, 1, 1, c) == (SEL | UP | A));  // Up already held: not a combo
    CHECK(guide_keys_filter(&k, 0, 0, 1, 1, c) == 0);
    CHECK(guide_keys_filter(&k, 0, SEL | R, 1, 0, c) == (SEL | R) && !c[GC_NEXT]);   // hidden: only Y
    CHECK(guide_keys_filter(&k, 0, SEL | R | Y, 1, 0, c) == (SEL | R) && c[GC_TOGGLE] == 1);
    CHECK(guide_keys_filter(&k, 0, 0, 1, 0, c) == 0);
    CHECK(guide_keys_filter(&k, 1, SEL | UP, 0, 1, c) == (SEL | UP) && c[GC_UP] == 1);   // nothing pinned: all the game's
}

static void overlay(const char *ppm)
{
    static char t[64 * 1024];
    size_t n = 0;
    n += (size_t)snprintf(t + n, sizeof t - n, "# Introduction\nThis guide covers every world. Read it while you play: hold Select and press Up or Down.\n\n");
    for (int w = 1; w <= 8; w++) {
        n += (size_t)snprintf(t + n, sizeof t - n, "# World %d\n## Part 1\n", w);
        for (int i = 0; i < 6; i++)
            n += (size_t)snprintf(t + n, sizeof t - n, "Paragraph %d of world %d. Stomp the Goombas, but before you jump, be sure there are no blocks overhead.\n", i + 1, w);
    }
    guide_ov_prepare();                                     // nothing pinned
    CHECK(ov_sets == 0);
    CHECK(guide_ov_pin("org.test.kart", "Kart Racer (StrategyWiki)", "StrategyWiki, CC BY-SA 4.0 - strategywiki.org/wiki/Kart",
                       t, (uint32_t)n, 0, 0) == 0);
    guide_ov_prepare();
    CHECK(ov_buf && ov_argb && ov_w == GUIDE_PANEL_W && ov_h == 960 && ov_x == 1920 - 48 - GUIDE_PANEL_W && ov_y == 60);
    int sets = ov_sets;
    guide_ov_prepare();                                     // nothing changed: no new buffer
    CHECK(ov_sets == sets);
    // Select + Right: the next section; the game doesn't get Right
    uint32_t SEL = 1u << PAD_BACK, R = 1u << PAD_RIGHT, Y = 1u << PAD_Y, D = 1u << PAD_DOWN;
    CHECK(guide_ov_pad(0, SEL) == SEL);
    CHECK(guide_ov_pad(0, SEL | R) == SEL);
    guide_ov_pad(0, SEL); guide_ov_pad(0, SEL | R); guide_ov_pad(0, SEL);   // twice: World 2
    guide_ov_prepare();
    struct pin_guide_where w;
    CHECK(guide_ov_where(&w) == 1 && w.line == 11 && w.shown == 1);   // "# World 2"
    guide_ov_pad(0, SEL | D); guide_ov_pad(0, SEL);
    guide_ov_prepare();
    CHECK(guide_ov_where(&w) == 1 && w.line > 11);
    if (ppm) {                                              // the panel over a grey picture
        FILE *f = fopen(ppm, "wb");
        fprintf(f, "P6\n%d %d\n255\n", 1920, 1080);
        const uint32_t *px = ov_buf;
        for (int y = 0; y < 1080; y++)
            for (int x = 0; x < 1920; x++) {
                int g = ((x / 64 + y / 64) & 1) ? 0x60 : 0x90;
                unsigned char o[3] = { (unsigned char)g, (unsigned char)(g + 0x20), (unsigned char)g };
                int px_ = x - ov_x, py = y - ov_y;
                if (px_ >= 0 && py >= 0 && px_ < (int)ov_w && py < (int)ov_h) {
                    uint32_t c = px[py * ov_w + px_], a = c >> 24;
                    for (int k = 0; k < 3; k++) {
                        unsigned v = (c >> (16 - 8 * k)) & 255;
                        o[k] = (unsigned char)((v * a + o[k] * (255 - a)) / 255);
                    }
                }
                fwrite(o, 1, 3, f);
            }
        fclose(f);
    }
    // Select + Y hides it (the plane goes), again shows it
    guide_ov_pad(0, SEL | Y); guide_ov_pad(0, SEL); guide_ov_pad(0, 0);
    guide_ov_prepare();
    CHECK(ov_buf == 0);
    CHECK(guide_ov_pad(0, SEL | D) == (SEL | D));          // hidden: Select + Down is the game's
    guide_ov_pad(0, SEL | Y); guide_ov_pad(0, 0);
    guide_ov_prepare();
    CHECK(ov_buf != 0);
    // another game in front: hidden, combos pass
    front_id = "org.test.other";
    guide_ov_prepare();
    CHECK(ov_buf == 0);
    CHECK(guide_ov_pad(0, SEL | R) == (SEL | R));
    guide_ov_pad(0, 0);
    front_id = "org.test.kart";
    front_on = 0;                                           // the mini-dash is up
    guide_ov_prepare();
    CHECK(ov_buf == 0);
    front_on = 1;
    guide_ov_prepare();
    CHECK(ov_buf != 0);
    guide_ov_unpin();
    guide_ov_prepare();
    CHECK(ov_buf == 0 && guide_ov_where(&w) == 0);
}

int main(int argc, char **argv)
{
    text_model();
    combos();
    overlay(argc > 1 ? argv[1] : 0);
    printf("guide overlay host: %s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
