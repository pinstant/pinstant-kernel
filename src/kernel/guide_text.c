// guide_text.c - see guide_text.h. SPDX-License-Identifier: MIT
#include "guide_text.h"
#include "gamepad.h"

uint32_t guide_index(const char *t, uint32_t len, uint32_t *off, uint32_t max)
{
    uint32_t n = 0, i = 0;
    while (i < len && n < max) {
        off[n++] = i;
        while (i < len && t[i] != '\n') i++;
        i++;                                        // past the '\n'
    }
    return n;
}

int guide_line(const struct guide_text *g, uint32_t i, const char **s, int *n)
{
    if (i >= g->n) { *s = ""; *n = 0; return GT_TEXT; }
    uint32_t a = g->off[i], b = a;
    while (b < g->len && g->t[b] != '\n') b++;
    if (b > a && g->t[b - 1] == '\r') b--;
    const char *p = g->t + a;
    int len = (int)(b - a), kind = GT_TEXT;
    if (len >= 3 && p[0] == '#' && p[1] == '#' && p[2] == ' ') { kind = GT_SUB; p += 3; len -= 3; }
    else if (len >= 2 && p[0] == '#' && p[1] == ' ') { kind = GT_SECTION; p += 2; len -= 2; }
    *s = p; *n = len;
    return kind;
}

int guide_wrap(const struct guide_text *g, uint32_t i, int width, guide_width_fn w, int *start, int *len)
{
    const char *s;
    int n, rows = 0, at = 0;
    guide_line(g, i, &s, &n);
    if (n == 0) { start[0] = 0; len[0] = 0; return 1; }
    while (at < n && rows < GUIDE_ROWS_MAX) {
        // the longest run from `at` that fits, cut after a space when it can be
        int end = at, cut = -1;
        while (end < n && w(s + at, end + 1 - at) <= width) { if (s[end] == ' ') cut = end; end++; }
        if (end < n && cut >= at) end = cut + 1;   // break after the space
        if (end == at) end = at + 1;              // one glyph wider than the panel
        int l = end - at;
        while (l > 0 && s[at + l - 1] == ' ') l--;   // trailing spaces aren't drawn
        start[rows] = at; len[rows] = l; rows++;
        at = end;
        while (at < n && s[at] == ' ') at++;
    }
    return rows ? rows : 1;
}

void guide_scroll(const struct guide_text *g, struct guide_pos *p, int rows, int width, guide_width_fn w)
{
    static int st[GUIDE_ROWS_MAX], ln[GUIDE_ROWS_MAX];
    if (!g->n) { p->line = 0; p->row = 0; return; }
    if (p->line >= g->n) { p->line = g->n - 1; p->row = 0; }
    while (rows > 0) {
        int r = guide_wrap(g, p->line, width, w, st, ln);
        if (p->row + 1 < r) { p->row++; rows--; continue; }
        if (p->line + 1 >= g->n) break;            // the last row stays at the top at most
        p->line++; p->row = 0; rows--;
    }
    while (rows < 0) {
        if (p->row > 0) { p->row--; rows++; continue; }
        if (p->line == 0) break;
        p->line--;
        p->row = guide_wrap(g, p->line, width, w, st, ln) - 1;
        rows++;
    }
}

uint32_t guide_section(const struct guide_text *g, uint32_t from, int dir)
{
    const char *s;
    int n;
    if (dir > 0) {
        for (uint32_t i = from + 1; i < g->n; i++) if (guide_line(g, i, &s, &n) == GT_SECTION) return i;
        return from;
    }
    if (from >= g->n) from = g->n ? g->n - 1 : 0;
    for (uint32_t i = from; i-- > 0;) if (guide_line(g, i, &s, &n) == GT_SECTION) return i;
    return from;
}

int guide_section_of(const struct guide_text *g, uint32_t i, int *index, int *count)
{
    const char *s;
    int n, at = -1, k = 0, c = 0;
    for (uint32_t j = 0; j < g->n; j++)
        if (guide_line(g, j, &s, &n) == GT_SECTION) {
            if (j <= i) { at = (int)j; k = c; }
            c++;
        }
    if (index) *index = at < 0 ? -1 : k;
    if (count) *count = c;
    return at;
}

uint32_t guide_keys_filter(struct guide_keys *k, int slot, uint32_t buttons, int active, int shown,
                           uint32_t counts[GC_COUNT])
{
    if (slot < 0 || slot >= 8) return buttons;
    static const struct { int bit, cmd; } map[] = {
        { PAD_UP, GC_UP }, { PAD_DOWN, GC_DOWN }, { PAD_LB, GC_PGUP }, { PAD_RB, GC_PGDN },
        { PAD_LEFT, GC_PREV }, { PAD_RIGHT, GC_NEXT }, { PAD_Y, GC_TOGGLE } };
    uint32_t prev = k->raw[slot];
    k->raw[slot] = buttons;
    if (active && (buttons & (1u << PAD_BACK)))
        for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
            uint32_t b = 1u << map[i].bit;
            if (!(buttons & b) || (prev & b)) continue;             // a new press only
            if (!shown && map[i].cmd != GC_TOGGLE) continue;        // hidden: only Y is ours
            k->eaten[slot] |= b;
            counts[map[i].cmd]++;
        }
    k->eaten[slot] &= buttons;                                      // released: the game may have it again
    return buttons & ~k->eaten[slot];
}
