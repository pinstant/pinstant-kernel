// guide_ov.c - the guide overlay (guide_ov.h, docs/guide-overlay.md). One ARGB
// plane on HVS overlay slot 8, painted by the CPU only when the text moves
// (a scroll, a section jump, show / hide), inside display-list builds that
// happen anyway: no flip, no GPU job, no allocation. The game keeps running
// and keeps its input, except the Select combos (guide_text.c).
// SPDX-License-Identifier: MIT
#include "guide_ov.h"
#include "guide_text.h"
#include "hvs.h"
#include "sysui_draw.h"
#include <stdio.h>
#include <string.h>

void dcache_clean_range(const void *, unsigned long);

// Over arbitrary game pictures: fixed colours, as the performance overlay's.
#define C_BG    0x141824u
#define C_TEXT  0xffffffu
#define C_DIM   0xa3aec2u
#define C_SECT  0x7cc4ffu
#define C_SUB   0xc4b5fdu
#define C_RULE  0x39425au
#define A_PLATE 0xb8000000u            // ~72 %: the game shows through

#define PAD_X   22
#define HEAD_H  74
#define FOOT_H  66

static char text[PIN_GUIDE_TEXT_MAX];
static uint32_t offs[GUIDE_LINES_MAX];
// The two panel buffers (4.1 MB) do not fit in the kernel image beside live
// run and SOC1 when the dashboard is built in (link.ld's 288 MB limit), so
// on the console they live in a fixed range of ordinary cached RAM claimed in
// PLATFORM_PLAN.md 1a: 0x2C20_0000..0x2C9F_FFFF (8 MB, 4 MB each), as the
// mini-dash panel does. Not cleared at boot: paint() fills the whole panel
// before it is shown. Redrawn from state, in no snapshot.
#ifdef HOST
static uint32_t __attribute__((aligned(64))) pixels_mem[2][GUIDE_PANEL_W * GUIDE_PANEL_HMAX];
#define pixels_at(i) (pixels_mem[i])
#else
#define GUIDE_PANEL_MEM_ADDR  0x2C200000UL
#define GUIDE_PANEL_MEM_BYTES 0x00800000UL
#define pixels_at(i) ((uint32_t *)(GUIDE_PANEL_MEM_ADDR + (unsigned long)(i) * (GUIDE_PANEL_MEM_BYTES / 2)))
_Static_assert((unsigned long)GUIDE_PANEL_W * GUIDE_PANEL_HMAX * 4 <= GUIDE_PANEL_MEM_BYTES / 2, "the guide panel range holds both buffers");
#endif

static struct {
    int pinned, shown, left;
    char game[PIN_GUIDE_ID], title[PIN_GUIDE_TITLE], credit[PIN_GUIDE_CREDIT];
    struct guide_text g;
    struct guide_pos pos;
    int dirty, painted, on_screen, buffer, fonts, x, y, h;
} G;
static int active, shown_now;          // read by the pad path (another core): atomics
static struct guide_keys keys;
static uint32_t counts[GC_COUNT];

static int width_of(const char *s, int n)
{
    int w = 0;
    char c[2] = { 0, 0 };
    for (int i = 0; i < n; i++) { c[0] = s[i]; w += su_text_w(&sysui_f_body, c); }
    return w;
}

static int body_w(void) { return GUIDE_PANEL_W - 2 * PAD_X - 10; }   // 10: the scroll bar

uint32_t guide_ov_pad(int slot, uint32_t buttons)
{
    if (slot < 0 || slot >= 8) return buttons;
    int a = __atomic_load_n(&active, __ATOMIC_ACQUIRE);
    if (!a && !keys.eaten[slot]) { keys.raw[slot] = buttons; return buttons; }   // the usual case: one load
    uint32_t c[GC_COUNT] = { 0 };
    uint32_t out = guide_keys_filter(&keys, slot, buttons, a, __atomic_load_n(&shown_now, __ATOMIC_RELAXED), c);
    for (int i = 0; i < GC_COUNT; i++) if (c[i]) __atomic_fetch_add(&counts[i], c[i], __ATOMIC_RELEASE);
    return out;
}

static void ascii_copy(char *o, size_t cap, const char *s)
{
    size_t n = 0;
    for (; s && *s && n + 1 < cap; s++) o[n++] = (unsigned char)*s < 128 ? *s : '?';
    o[n] = 0;
}

int guide_ov_pin(const char *game, const char *title, const char *credit, const char *t, uint32_t len,
                 uint32_t line, uint32_t flags)
{
    if (!game || !game[0] || len > PIN_GUIDE_TEXT_MAX || (len && !t)) return -1;
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    G.pinned = 0;
    memcpy(text, t, len);
    G.g.t = text; G.g.len = len; G.g.off = offs;
    G.g.n = guide_index(text, len, offs, GUIDE_LINES_MAX);
    snprintf(G.game, sizeof G.game, "%s", game);
    ascii_copy(G.title, sizeof G.title, title);
    ascii_copy(G.credit, sizeof G.credit, credit);
    G.pos.line = G.g.n && line >= G.g.n ? G.g.n - 1 : line; G.pos.row = 0;
    G.left = (flags & PIN_GUIDE_LEFT) != 0;
    G.shown = !(flags & PIN_GUIDE_HIDE);
    G.dirty = 1;
    G.pinned = 1;
    return 0;
}

int guide_ov_unpin(void)
{
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    G.pinned = 0;
    return 0;
}

int guide_ov_where(struct pin_guide_where *o)
{
    if (!G.pinned) return 0;
    memset(o, 0, sizeof *o);
    snprintf(o->game, sizeof o->game, "%s", G.game);
    o->line = G.pos.line;
    o->shown = (uint32_t)G.shown;
    o->lines = G.g.n;
    return 1;
}

static void hide(void)
{
    if (G.on_screen) hvs_set_overlay(GUIDE_OV_SLOT, 0, 0, 0, 0, 0, 0);
    G.on_screen = 0;
}

static void paint(int h)
{
    static int st[GUIDE_ROWS_MAX], ln[GUIDE_ROWS_MAX];
    int w = GUIDE_PANEL_W;
    G.buffer ^= 1;
    uint32_t *px = pixels_at(G.buffer);
    struct surf s = { px, w, h, w };
    char row[400], u[160];
    su_fill(&s, 0, 0, w, h, C_BG);
    // header: the title, where we are
    su_text(&s, &sysui_f_body, PAD_X, 12, G.title[0] ? G.title : "Guide", C_TEXT, w - PAD_X);
    int si, sc, at = guide_section_of(&G.g, G.pos.line, &si, &sc);
    if (at >= 0) {
        const char *hs; int hn;
        guide_line(&G.g, (uint32_t)at, &hs, &hn);
        snprintf(u, sizeof u, "%d of %d: %.*s", si + 1, sc, hn > 100 ? 100 : hn, hs);
    } else snprintf(u, sizeof u, sc ? "Start (%d sections)" : "Start", sc);
    for (char *p = u; *p; p++) if ((unsigned char)*p >= 128) *p = '?';
    su_text(&s, &sysui_f_small, PAD_X, 44, u, C_DIM, w - PAD_X);
    su_fill(&s, PAD_X, HEAD_H - 2, w - 2 * PAD_X, 1, C_RULE);
    // body rows from the top position
    int lh = sysui_f_body.line + 2, y = HEAD_H + 8, bottom = h - FOOT_H - 4, bw = body_w();
    uint32_t line = G.pos.line;
    int first = G.pos.row;
    while (line < G.g.n && y + lh <= bottom) {
        const char *ls; int n;
        int kind = guide_line(&G.g, line, &ls, &n);
        int rows = guide_wrap(&G.g, line, bw, width_of, st, ln);
        uint32_t c = kind == GT_SECTION ? C_SECT : kind == GT_SUB ? C_SUB : C_TEXT;
        for (int r = first; r < rows && y + lh <= bottom; r++) {
            int l = ln[r] < (int)sizeof row - 1 ? ln[r] : (int)sizeof row - 1;
            memcpy(row, ls + st[r], (size_t)l); row[l] = 0;
            su_text(&s, &sysui_f_body, PAD_X, y, row, c, 0);
            if (kind == GT_SECTION && r == rows - 1) su_fill(&s, PAD_X, y + lh - 3, su_text_w(&sysui_f_body, row), 2, C_SECT);
            y += lh;
        }
        first = 0;
        line++;
    }
    if (!G.g.n) su_text(&s, &sysui_f_small, PAD_X, y, "(empty guide)", C_DIM, 0);
    // scroll bar: where the top line is in the whole text
    int bt = HEAD_H + 8, bh = bottom - bt;
    su_fill(&s, w - PAD_X + 6, bt, 4, bh, C_RULE);
    if (G.g.n > 1) {
        int th = bh / 12 < 24 ? 24 : bh / 12;
        int ty = bt + (int)((int64_t)(bh - th) * G.pos.line / (G.g.n - 1));
        su_fill(&s, w - PAD_X + 6, ty, 4, th, C_DIM);
    }
    // footer: the credit (licence) and the keys
    su_fill(&s, PAD_X, h - FOOT_H, w - 2 * PAD_X, 1, C_RULE);
    su_text(&s, &sysui_f_small, PAD_X, h - FOOT_H + 8, G.credit[0] ? G.credit : "Your own guide", C_DIM, w - PAD_X);
    su_text(&s, &sysui_f_small, PAD_X, h - FOOT_H + 34, "Select+ Y hide  Up/Dn scroll  LB/RB page  L/R section", C_DIM, w - PAD_X);
    // the plate is see-through, everything on it opaque
    for (unsigned long i = 0, n = (unsigned long)w * (unsigned long)h; i < n; i++)
        px[i] |= px[i] == C_BG ? A_PLATE : 0xff000000u;
    dcache_clean_range(px, (unsigned long)w * (unsigned long)h * 4);
    G.h = h;
}

static int take(int c) { return (int)__atomic_exchange_n(&counts[c], 0, __ATOMIC_ACQUIRE); }

void guide_ov_prepare(void)
{
    if (!G.pinned) { if (G.on_screen) hide(); return; }
    char id[PIN_GUIDE_ID];
    int front = guide_src_front(id, sizeof id) && !strcmp(id, G.game);
    __atomic_store_n(&active, front, __ATOMIC_RELEASE);
    int cmd[GC_COUNT];
    for (int i = 0; i < GC_COUNT; i++) cmd[i] = take(i);
    if (!front) { hide(); return; }
    if (cmd[GC_TOGGLE] & 1) { G.shown = !G.shown; G.dirty = 1; }
    __atomic_store_n(&shown_now, G.shown, __ATOMIC_RELAXED);
    if (!G.shown) { hide(); return; }
    unsigned sw = 0, sh = 0;
    hvs_screen_size(&sw, &sh);
    int h = (int)sh - 2 * GUIDE_MARGIN_Y;
    if (h > GUIDE_PANEL_HMAX) h = GUIDE_PANEL_HMAX;
    if (h < 240 || (int)sw < GUIDE_PANEL_W + 2 * GUIDE_MARGIN_X) { hide(); return; }
    int lh = sysui_f_body.line + 2, page = (h - HEAD_H - FOOT_H - 12) / (lh ? lh : 1) - 1;
    if (!G.fonts) { sysui_fonts_init(); G.fonts = 1; lh = sysui_f_body.line + 2; page = (h - HEAD_H - FOOT_H - 12) / lh - 1; }
    int rows = 3 * (cmd[GC_DOWN] - cmd[GC_UP]) + page * (cmd[GC_PGDN] - cmd[GC_PGUP]);
    if (rows) { guide_scroll(&G.g, &G.pos, rows, body_w(), width_of); G.dirty = 1; }
    for (int i = 0; i < cmd[GC_NEXT]; i++) { G.pos.line = guide_section(&G.g, G.pos.line, 1); G.pos.row = 0; G.dirty = 1; }
    for (int i = 0; i < cmd[GC_PREV]; i++) {
        uint32_t l = G.pos.row ? G.pos.line + 1 : G.pos.line;   // inside a heading's own rows: that heading
        G.pos.line = guide_section(&G.g, l, -1); G.pos.row = 0; G.dirty = 1;
    }
    if (G.dirty || !G.painted || h != G.h) { paint(h); G.dirty = 0; G.painted = 1; }
    int x = G.left ? GUIDE_MARGIN_X : (int)sw - GUIDE_MARGIN_X - GUIDE_PANEL_W, y = ((int)sh - h) / 2;
    static const void *shown_buf;
    if (!G.on_screen || shown_buf != pixels_at(G.buffer) || G.x != x || G.y != y) {
        hvs_set_overlay_argb(GUIDE_OV_SLOT, 1);
        hvs_set_overlay(GUIDE_OV_SLOT, pixels_at(G.buffer), GUIDE_PANEL_W, (unsigned)h, GUIDE_PANEL_W * 4, x, y);
        shown_buf = pixels_at(G.buffer);
        G.on_screen = 1; G.x = x; G.y = y;
    }
}

#ifndef HOST
#include "loader.h"
#include "loader_int.h"
#include "sysui.h"
#include "guest.h"
#include "launch_cover.h"
extern struct prog progs[];
int guide_src_front(char *id, size_t cap)
{
    const struct prog *g = &progs[SLOT_GAME];
    if (g->state != PROG_RUNNING || sysui_active() || guest_micro_running() || launch_cover_showing()) return 0;
    snprintf(id, cap, "%s", g->id);
    return 1;
}
#endif
