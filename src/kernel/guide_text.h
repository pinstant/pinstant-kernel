// guide_text.h - the guide overlay's pure parts (docs/guide-overlay.md): the
// text model (lines, word wrap, scrolling, sections) and the button-combo
// filter. No drawing, no globals: test/guide_overlay_host runs them on the PC.
// SPDX-License-Identifier: MIT
#ifndef GUIDE_TEXT_H
#define GUIDE_TEXT_H
#include <stdint.h>

// ---- text --------------------------------------------------------------------
enum { GT_TEXT = 0, GT_SECTION, GT_SUB };
struct guide_text {
    const char *t;
    uint32_t len;
    const uint32_t *off;              // start of each line in t
    uint32_t n;                       // lines
};
// Index the lines of t into off[0..max); returns the count (a final line
// without '\n' counts; text past max lines is left out).
uint32_t guide_index(const char *t, uint32_t len, uint32_t *off, uint32_t max);
// Line i without its '\n' and heading marker; -> GT_*.
int guide_line(const struct guide_text *g, uint32_t i, const char **s, int *n);

// Width in pixels of s[0..n) in the panel's font.
typedef int (*guide_width_fn)(const char *s, int n);
#define GUIDE_ROWS_MAX 256            // rows one line may wrap to (more are cut)
// Word-wrap line i into rows at most width px wide: row r is
// s + start[r], len[r] (s from guide_line). An empty line is one empty row.
int guide_wrap(const struct guide_text *g, uint32_t i, int width, guide_width_fn w, int *start, int *len);

struct guide_pos { uint32_t line; int row; };   // the top of the panel
// Move by rows (+ down, - up), clamped to the text.
void guide_scroll(const struct guide_text *g, struct guide_pos *p, int rows, int width, guide_width_fn w);
// The next (dir > 0) or previous section heading from line `from`; a
// previous jump from inside a section goes to its own heading first.
// -> the line, or `from` when there is none that way.
uint32_t guide_section(const struct guide_text *g, uint32_t from, int dir);
// The section line i is in (its heading's line), -1 before the first one;
// *index = its number from 0, *count = how many.
int guide_section_of(const struct guide_text *g, uint32_t i, int *index, int *count);

// ---- combos -------------------------------------------------------------------
// Hold Select (PAD_BACK) and press: Up / Down scroll, LB / RB a page,
// Left / Right the section, Y shows / hides (Y alone is the game's). Pressed with Select held, those
// buttons go to the overlay, not the game, until they are released. Select
// itself still reaches the game.
enum { GC_UP, GC_DOWN, GC_PGUP, GC_PGDN, GC_PREV, GC_NEXT, GC_TOGGLE, GC_COUNT };
struct guide_keys { uint32_t raw[8], eaten[8]; };
// One pad's new state (bits 1 << PAD_*): what apps get. active = a guide is
// pinned over the game in front; shown = the panel is on screen (only Select + Y
// is taken while it is hidden). counts[GC_*] += presses.
uint32_t guide_keys_filter(struct guide_keys *k, int slot, uint32_t buttons, int active, int shown,
                           uint32_t counts[GC_COUNT]);
#endif
