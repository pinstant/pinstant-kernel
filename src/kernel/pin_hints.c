/* pin_hints.c - control-hint glyphs and the hint bar (pin_hints.h,
 * docs/control-hints.md). Pure C: no kernel calls, no allocation. The
 * kernel (src/kernel/pin_hints.c, the mini-dash) and the dashboard
 * (src/ui/pin_hints.c) carry verbatim copies of this file: change it here
 * and copy it there.
 *
 * The style is the dashboard's hint bar (its .ps-key caps): 34 px caps and
 * round face buttons, 28 px bumper pills, a 10 px gap to the label, 36 px
 * to the next hint. Every glyph is drawn from rounded rectangles, rings,
 * short strokes and text: no artwork.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#if defined(__has_include)
#if __has_include("pin_hints.h")
#include "pin_hints.h"
#else
#include <pinstant/pin_hints.h>
#endif
#else
#include <pinstant/pin_hints.h>
#endif
#include <string.h>

/* ---- style ------------------------------------------------------------- */
void pin_hints_style_default(struct pin_hints_style *s, int light)
{
    if (!light) {                       /* the design tokens (ui_tokens.h) */
        s->slate = 0xFF39333Fu; s->ink = 0xFFFFFFFFu; s->muted = 0xFFB8B2C0u;
        s->face[0] = 0xFF48C78Eu; s->face[1] = 0xFFF06464u; s->face[2] = 0xFF65A9EFu; s->face[3] = 0xFFF2B84Bu;
        s->on_face = 0xFF0D0B10u;
    } else {
        s->slate = 0xFFD6D0DCu; s->ink = 0xFF17141Cu; s->muted = 0xFF5D5666u;
        s->face[0] = 0xFF1A7F52u; s->face[1] = 0xFFC62F2Fu; s->face[2] = 0xFF2A6FBFu; s->face[3] = 0xFF9A6700u;
        s->on_face = 0xFFFFFFFFu;
    }
    s->shade = 0x59000000u;
}

int pin_hints_family_of(int pad_kind)
{
    switch (pad_kind) {
    case 2: case 3: return PIN_HINT_FAMILY_XBOX;          /* PIN_PAD_KIND_XBOX360, _XBOXONE */
    case 4: case 5: return PIN_HINT_FAMILY_PLAYSTATION;   /* _PS4, _PS5 */
    case 6: return PIN_HINT_FAMILY_NINTENDO;              /* _SWITCH */
    case 1: return PIN_HINT_FAMILY_GENERIC;
    default: return PIN_HINT_FAMILY_XBOX;
    }
}

void pin_hints_ctx_init(struct pin_hints_ctx *cx, const struct pin_input_hint *st, int light)
{
    memset(cx, 0, sizeof *cx);
    pin_hints_style_default(&cx->style, light);
    if (!st) return;
    cx->pad = st->device == PIN_HINT_DEV_PAD;
    cx->family = st->family <= PIN_HINT_FAMILY_GENERIC ? st->family : PIN_HINT_FAMILY_XBOX;
    cx->swapped = (st->flags & PIN_HINT_F_SWAPPED) != 0;
}

/* ---- primitives built on the callbacks ---------------------------------- */
#define RECT(d, x, y, w, h, c) (d)->rrect((d)->user, x, y, w, h, 0, c)
static float tw(const struct pin_hints_draw *d, int f, const char *s) { return d->text_w(d->user, f, s); }
static void text_c(const struct pin_hints_draw *d, int f, float cx, float cy, uint32_t c, const char *s)
{
    d->text(d->user, f, cx - tw(d, f, s) / 2, cy - d->line(d->user, f) / 2 - 1, c, s);
}
static float fabs_(float v) { return v < 0 ? -v : v; }
/* A line from short square dabs (any backend can draw it). */
static void stroke(const struct pin_hints_draw *d, float x0, float y0, float x1, float y1, float t, uint32_t c)
{
    float dx = x1 - x0, dy = y1 - y0, len = fabs_(dx) > fabs_(dy) ? fabs_(dx) : fabs_(dy);
    int n = (int)(len * 1.5f) + 1;
    for (int i = 0; i <= n; i++) {
        float k = (float)i / (float)n;
        RECT(d, x0 + dx * k - t / 2, y0 + dy * k - t / 2, t, t, c);
    }
}
/* An arrow 14 px long centred on (x, y): dir 0 left, 1 right, 2 up, 3 down. */
static void arrow(const struct pin_hints_draw *d, float x, float y, int dir, uint32_t c)
{
    float ux = dir == 0 ? -1 : dir == 1 ? 1 : 0, uy = dir == 2 ? -1 : dir == 3 ? 1 : 0;
    float tx = x + ux * 7, ty = y + uy * 7;                /* the tip */
    stroke(d, x - ux * 7, y - uy * 7, tx, ty, 2.2f, c);
    stroke(d, tx, ty, tx - ux * 5 + uy * 5, ty - uy * 5 + ux * 5, 2.2f, c);
    stroke(d, tx, ty, tx - ux * 5 - uy * 5, ty - uy * 5 - ux * 5, 2.2f, c);
}

/* ---- key caps ------------------------------------------------------------ */
/* Arrow caps: "<>" left-right, "^v" up-down, "arrows" all four, or the
 * UTF-8 arrows themselves. Returns the directions (bit per dir), 0 = text. */
static unsigned arrow_cap(const char *k)
{
    if (!strcmp(k, "<>")) return 3;
    if (!strcmp(k, "^v")) return 12;
    if (!strcmp(k, "arrows")) return 15;
    unsigned m = 0;
    const unsigned char *p = (const unsigned char *)k;
    while (*p) {                                   /* U+2190..2193 = E2 86 90..93 */
        if (p[0] == 0xE2 && p[1] == 0x86 && p[2] >= 0x90 && p[2] <= 0x93) {
            static const unsigned bit[4] = { 1, 4, 2, 8 };   /* left up right down */
            m |= bit[p[2] - 0x90]; p += 3;
        } else return 0;
    }
    return m;
}
static float key_cap(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, const char *k, int draw)
{
    unsigned am = arrow_cap(k);
    int na = 0;
    for (int i = 0; i < 4; i++) na += (am >> i) & 1;
    float inner = am ? na * 14.0f + (na - 1) * 5.0f : tw(d, PIN_HINTS_FACE_KEY, k);
    float kw = 16 + inner;
    if (kw < 34) kw = 34;
    if (draw) {
        const struct pin_hints_style *s = &cx->style;
        d->rrect(d->user, x, cy - 17, kw, 34, 8, s->slate);
        RECT(d, x + 6, cy + 14, kw - 12, 3, s->shade);             /* inset 0 -3px shade */
        if (am) {
            float ax = x + kw / 2 - inner / 2 + 7;
            for (int i = 0; i < 4; i++)                            /* left right up down */
                if (am & (1u << i)) { arrow(d, ax, cy, i, s->ink); ax += 19; }
        } else text_c(d, PIN_HINTS_FACE_KEY, x + kw / 2, cy, s->ink, k);
    }
    return kw;
}
/* The caps of a space-separated list, 6 px apart. */
static float caps(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, const char *keys, int draw)
{
    float w = 0;
    char k[24];
    while (keys && *keys) {
        size_t n = 0;
        while (keys[n] && keys[n] != ' ') n++;
        if (n) {
            size_t m = n < sizeof k ? n : sizeof k - 1;
            memcpy(k, keys, m); k[m] = 0;
            if (w > 0) w += 6;
            w += key_cap(d, cx, x + w, cy, k, draw);
        }
        keys += n + (keys[n] == ' ');
    }
    return w;
}

/* ---- pad glyphs ------------------------------------------------------------ */
/* A pill with text (bumpers, triggers, Home). */
static float pill(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, const char *t, int draw)
{
    float pw = 16 + tw(d, PIN_HINTS_FACE_KEY, t);
    if (pw < 28) pw = 28;
    if (draw) {
        d->rrect(d->user, x, cy - 14, pw, 28, 14, cx->style.slate);
        text_c(d, PIN_HINTS_FACE_KEY, x + pw / 2, cy, cx->style.ink, t);
    }
    return pw;
}
static const char *shoulder(int fam, int which)      /* 0 LB 1 RB 2 LT 3 RT */
{
    static const char *xb[4] = { "LB", "RB", "LT", "RT" }, *nb[4] = { "L", "R", "ZL", "ZR" }, *pb[4] = { "L1", "R1", "L2", "R2" };
    return (fam == PIN_HINT_FAMILY_NINTENDO ? nb : fam == PIN_HINT_FAMILY_PLAYSTATION ? pb : xb)[which];
}
/* A face button by position: 0 south, 1 east, 2 west, 3 north. */
static float face(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, int pos, int draw)
{
    if (!draw) return 34;
    const struct pin_hints_style *s = &cx->style;
    int fam = cx->family;
    if (fam == PIN_HINT_FAMILY_PLAYSTATION) {
        float c = x + 17;
        d->rrect(d->user, x, cy - 17, 34, 34, 17, s->slate);
        RECT(d, x + 9, cy + 14, 16, 3, 0x40000000u);
        if (pos == 0) { stroke(d, c - 7, cy - 7, c + 7, cy + 7, 2.5f, s->ink); stroke(d, c + 7, cy - 7, c - 7, cy + 7, 2.5f, s->ink); }  /* cross */
        else if (pos == 1) d->ring(d->user, c - 8, cy - 8, 16, 16, 8, 2.5f, s->ink);       /* circle */
        else if (pos == 2) d->ring(d->user, c - 7, cy - 7, 14, 14, 1.5f, 2.5f, s->ink);    /* square */
        else {                                                                         /* triangle */
            float top = cy - 8, bot = cy + 6, hw = 8.5f;
            stroke(d, c, top, c - hw, bot, 2.5f, s->ink);
            stroke(d, c, top, c + hw, bot, 2.5f, s->ink);
            stroke(d, c - hw, bot, c + hw, bot, 2.5f, s->ink);
        }
        return 34;
    }
    static const char *xl[4] = { "A", "B", "X", "Y" }, *nl[4] = { "B", "A", "Y", "X" };
    int coloured = fam == PIN_HINT_FAMILY_XBOX;
    d->rrect(d->user, x, cy - 17, 34, 34, 17, coloured ? s->face[pos] : s->slate);
    RECT(d, x + 9, cy + 14, 16, 3, 0x40000000u);
    text_c(d, PIN_HINTS_FACE_KEY, x + 17, cy, coloured ? s->on_face : s->ink, (fam == PIN_HINT_FAMILY_NINTENDO ? nl : xl)[pos]);
    return 34;
}
/* The small centre buttons: which 0 = view/select, 1 = menu/start. */
static float centre(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, int which, int draw)
{
    if (!draw) return 34;
    const struct pin_hints_style *s = &cx->style;
    int fam = cx->family;
    d->rrect(d->user, x, cy - 13, 34, 26, 13, s->slate);
    if (fam == PIN_HINT_FAMILY_NINTENDO) {
        d->rrect(d->user, x + 10, cy - 1.5f, 14, 3, 1.5f, s->ink);                         /* minus */
        if (which) d->rrect(d->user, x + 15.5f, cy - 7, 3, 14, 1.5f, s->ink);              /* plus */
    } else if (which == 1)
        for (int i = 0; i < 3; i++) d->rrect(d->user, x + 10, cy - 6 + i * 5, 14, 2.5f, 1.25f, s->ink);   /* menu / options lines */
    else if (fam == PIN_HINT_FAMILY_PLAYSTATION)
        d->ring(d->user, x + 8, cy - 5, 18, 10, 3, 2, s->ink);                             /* the touchpad */
    else {
        d->ring(d->user, x + 10, cy - 6, 10, 8, 2, 2, s->ink);                             /* two small overlapping windows */
        d->ring(d->user, x + 14, cy - 2, 10, 8, 2, 2, s->ink);
    }
    return 34;
}
/* A stick: a ring with L or R. */
static float stick(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, int right, int draw)
{
    if (draw) {
        const struct pin_hints_style *s = &cx->style;
        d->rrect(d->user, x, cy - 17, 34, 34, 17, s->slate);
        d->ring(d->user, x + 5, cy - 12, 24, 24, 12, 2, s->ink);
        text_c(d, PIN_HINTS_FACE_KEY, x + 17, cy, s->ink, right ? "R" : "L");
    }
    return 34;
}
static float dpad(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, int draw)
{
    if (draw) {
        const struct pin_hints_style *s = &cx->style;
        d->rrect(d->user, x, cy - 17, 34, 34, 8, s->slate);
        d->rrect(d->user, x + 13.5f, cy - 10, 7, 20, 1.5f, s->ink);
        d->rrect(d->user, x + 7, cy - 3.5f, 20, 7, 1.5f, s->ink);
    }
    return 34;
}
static float pair(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy, int first, int draw)
{
    float w = pill(d, cx, x, cy, shoulder(cx->family, first), draw) + 6;
    return w + pill(d, cx, x + w, cy, shoulder(cx->family, first + 1), draw);
}

/* ---- the keyboard's defaults --------------------------------------------- */
static const char *default_keys(int a)
{
    switch (a) {
    case PIN_HINT_CONFIRM: case PIN_HINT_A: case PIN_HINT_START: return "Enter";
    case PIN_HINT_BACK: case PIN_HINT_B: return "Esc";
    case PIN_HINT_ALT: case PIN_HINT_X: return "X";
    case PIN_HINT_INFO: case PIN_HINT_Y: return "I";
    case PIN_HINT_MENU: return "M";
    case PIN_HINT_OPTIONS: case PIN_HINT_SELECT: return "Tab";
    case PIN_HINT_TAB_PREV: case PIN_HINT_LB: return "Q";
    case PIN_HINT_TAB_NEXT: case PIN_HINT_RB: return "E";
    case PIN_HINT_TABS: return "Q E";
    case PIN_HINT_PAGE: return "PgUp PgDn";
    case PIN_HINT_LT: return "PgUp";
    case PIN_HINT_RT: return "PgDn";
    case PIN_HINT_SCROLL: case PIN_HINT_UP_DOWN: return "^v";
    case PIN_HINT_LEFT_RIGHT: return "<>";
    case PIN_HINT_MOVE: case PIN_HINT_DPAD: return "arrows";
    case PIN_HINT_HOME: return "Home";
    default: return "";
    }
}

float pin_hints_glyph(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx,
                      float x, float cy, int a, const char *keys, int draw)
{
    if (!cx->pad || a == PIN_HINT_KEYS_ONLY)
        return caps(d, cx, x, cy, keys ? keys : default_keys(a), draw);
    int pos = -1;
    switch (a) {
    case PIN_HINT_CONFIRM: case PIN_HINT_A: pos = 0; break;
    case PIN_HINT_BACK: case PIN_HINT_B: pos = 1; break;
    case PIN_HINT_ALT: case PIN_HINT_X: pos = 2; break;
    case PIN_HINT_INFO: case PIN_HINT_Y: pos = 3; break;
    case PIN_HINT_MENU: case PIN_HINT_START: return centre(d, cx, x, cy, 1, draw);
    case PIN_HINT_OPTIONS: case PIN_HINT_SELECT: return centre(d, cx, x, cy, 0, draw);
    case PIN_HINT_TAB_PREV: case PIN_HINT_LB: return pill(d, cx, x, cy, shoulder(cx->family, 0), draw);
    case PIN_HINT_TAB_NEXT: case PIN_HINT_RB: return pill(d, cx, x, cy, shoulder(cx->family, 1), draw);
    case PIN_HINT_LT: return pill(d, cx, x, cy, shoulder(cx->family, 2), draw);
    case PIN_HINT_RT: return pill(d, cx, x, cy, shoulder(cx->family, 3), draw);
    case PIN_HINT_TABS: return pair(d, cx, x, cy, 0, draw);
    case PIN_HINT_PAGE: return pair(d, cx, x, cy, 2, draw);
    case PIN_HINT_SCROLL: case PIN_HINT_RS: return stick(d, cx, x, cy, 1, draw);
    case PIN_HINT_LS: return stick(d, cx, x, cy, 0, draw);
    case PIN_HINT_MOVE: case PIN_HINT_DPAD: return dpad(d, cx, x, cy, draw);
    case PIN_HINT_LEFT_RIGHT: return key_cap(d, cx, x, cy, "<>", draw);
    case PIN_HINT_UP_DOWN: return key_cap(d, cx, x, cy, "^v", draw);
    case PIN_HINT_HOME: return pill(d, cx, x, cy, "Home", draw);
    default: return 0;
    }
    if (cx->swapped) pos ^= 1;                  /* Nintendo layout: A is the east button */
    return face(d, cx, x, cy, pos, draw);
}

int pin_hints_shown(const struct pin_hints_ctx *cx, const struct pin_hint *h)
{
    if (cx->pad) return h->action != PIN_HINT_KEYS_ONLY && h->action >= 0 && h->action < PIN_HINT_ACTION_COUNT;
    const char *k = h->keys ? h->keys : default_keys(h->action);
    return k && *k;
}

#define MAXH 12
float pin_hints_bar_ex(const struct pin_hints_draw *d, const struct pin_hints_ctx *cx, float x, float cy,
                       const struct pin_hint *h, int n, unsigned flags, float max_w, int draw)
{
    float gw[MAXH], lw[MAXH], total = 0;
    int shown = 0;
    if (n > MAXH) n = MAXH;
    for (int i = 0; i < n; i++) {
        gw[i] = pin_hints_shown(cx, &h[i]) ? pin_hints_glyph(d, cx, 0, cy, h[i].action, h[i].keys, 0) : 0;
        if (gw[i] <= 0) continue;
        lw[i] = h[i].label && *h[i].label ? PIN_HINTS_LABEL_GAP + tw(d, PIN_HINTS_FACE_LABEL, h[i].label) : 0;
        total += gw[i] + lw[i];
        shown++;
    }
    float sep = PIN_HINTS_SEP;
    if (shown > 1 && max_w > 0 && total + sep * (shown - 1) > max_w) {
        sep = (max_w - total) / (shown - 1);
        if (sep < PIN_HINTS_SEP_MIN) sep = PIN_HINTS_SEP_MIN;
    }
    float span = shown ? total + sep * (shown - 1) : 0;
    float x0 = flags & PIN_HINTS_RIGHT ? x - span : x, px = x0;
    for (int i = 0; i < n; i++) {
        if (gw[i] <= 0) continue;
        if (draw) pin_hints_glyph(d, cx, px, cy, h[i].action, h[i].keys, 1);
        px += gw[i];
        if (lw[i] > 0 && draw)
            d->text(d->user, PIN_HINTS_FACE_LABEL, px + PIN_HINTS_LABEL_GAP, cy - d->line(d->user, PIN_HINTS_FACE_LABEL) / 2,
                    cx->style.muted, h[i].label);
        px += lw[i] + sep;
    }
    return flags & PIN_HINTS_RIGHT ? x0 : x0 + span;
}
