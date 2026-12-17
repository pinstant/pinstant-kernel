// sysui_glyph.c - the mini-dash's button hints: the dashboard's own key caps
// and pad glyphs, drawn the same way for the input used last.
//
// The dashboard (dashboard/src/ui/ui.c, "hint bar": key_cap, pad_glyph,
// draw_hints) is the reference. Everything here mirrors it: the same shapes
// and measurements, the same design tokens (src/ui/ui_tokens.h), the same
// pre-rasterised text (UI_FONT_KEY in the glyphs, UI_FONT_CAPTION for the
// labels) and the same cross icon, all from the shared UI atlas
// (src/ui/ui_atlas.c, synchronised from the dashboard), and the same rule for
// which set shows: the device used last (input_last_device, the call the
// dashboard makes through the ABI) and, for a pad, its family.
//
// SU_GLYPH_MIRROR_SHA256 is the hash of the dashboard's hint-bar source this
// file was written against (test/test_pad_glyph_mirror.py and the
// superproject's tools/check_contracts.py compare it): a change to the
// dashboard's glyphs fails the check until this file follows.
//
// GPL-2.0-or-later.
#include <string.h>
#include "sysui.h"
#include "sysui_draw.h"
#include "mdg.h"
#include "sysui_int.h"
#include "../ui/ui_atlas.h"
#include "../ui/ui_tokens.h"
#include "pin_hints.h"

#define SU_GLYPH_MIRROR_SHA256 "c8c09633217510e71e305d3bb5581e0a10c5362c85885c925801ca93f6b52906"
const char su_glyph_mirror_sha256[] = SU_GLYPH_MIRROR_SHA256;

// ---- the atlas pieces: two text styles and the cross icon -------------------
extern const unsigned char ui_atlas_rle[] __attribute__((weak));
extern const unsigned int ui_atlas_rle_len __attribute__((weak));
extern const unsigned short ui_icon_xy[UI_ICON_COUNT][UI_ICON_NSIZES][2] __attribute__((weak));
extern const ui_font_t ui_fonts[UI_FONT_COUNT] __attribute__((weak));
extern int ui_glyph_index(unsigned cp) __attribute__((weak));

enum { F_KEY, F_CAPTION, NFACE };
static const int face_font[NFACE] = { UI_FONT_KEY, UI_FONT_CAPTION };
#define NG 100                                   // ASCII 32..126 and the four arrows
#define ARROW0 199                               // ui_glyph_index(0x2190)
#define CROSS_N 24                               // the icon size ugfx_icon picks for 22 px
static struct cell { unsigned short ax, ay; unsigned char w, h; unsigned off; } cells[NFACE * NG + 1];
static unsigned char pool[56 * 1024];
static unsigned pool_n;
static int at_state;                             // 0 not taken, 1 ready, -1 no atlas

static int slot_of(int gi) { return gi >= 0 && gi < 95 ? gi : gi >= ARROW0 && gi < ARROW0 + 4 ? 95 + gi - ARROW0 : -1; }

static void cell_add(struct cell *c, int ax, int ay, int w, int h)
{
    if (w <= 0 || h <= 0 || pool_n + (unsigned)(w * h) > sizeof pool) return;
    c->ax = (unsigned short)ax; c->ay = (unsigned short)ay; c->w = (unsigned char)w; c->h = (unsigned char)h;
    c->off = pool_n; pool_n += (unsigned)(w * h);
}

// One pass over the RLE atlas (run-1, alpha pairs, row-major): rows holding a
// wanted cell are unpacked into a line and the cells cut from it.
static void atlas_take(void)
{
    if (!ui_atlas_rle || !&ui_atlas_rle_len || !ui_icon_xy || !ui_fonts || !ui_glyph_index) { at_state = -1; return; }
    static unsigned char rowmask[UI_ATLAS_H], line[UI_ATLAS_W];
    memset(cells, 0, sizeof cells); pool_n = 0;
    for (int f = 0; f < NFACE; f++)
        for (int gi = 0; gi < UI_GLYPHS; gi++) {
            int sl = slot_of(gi);
            if (sl < 0) continue;
            const ui_glyph_t *g = &ui_fonts[face_font[f]].g[gi];
            cell_add(&cells[f * NG + sl], g->x, g->y, g->w, g->h);
        }
    cell_add(&cells[NFACE * NG], ui_icon_xy[UI_ICON_X][1][0], ui_icon_xy[UI_ICON_X][1][1], CROSS_N, CROSS_N);
    int ncell = NFACE * NG + 1;
    for (int i = 0; i < ncell; i++)
        for (int y = 0; y < cells[i].h; y++)
            if (cells[i].ay + y < UI_ATLAS_H) rowmask[cells[i].ay + y] = 1;
    unsigned n = 0, total = UI_ATLAS_W * UI_ATLAS_H;
    for (unsigned k = 0; k + 1 < ui_atlas_rle_len && n < total; k += 2) {
        unsigned end = n + ui_atlas_rle[k] + 1u, a = ui_atlas_rle[k + 1];
        if (end > total) end = total;
        while (n < end) {
            unsigned y = n / UI_ATLAS_W, x0 = n - y * UI_ATLAS_W, seg = end - n;
            if (seg > UI_ATLAS_W - x0) seg = UI_ATLAS_W - x0;
            if (rowmask[y]) memset(line + x0, (int)a, seg);
            n += seg;
            if (x0 + seg == UI_ATLAS_W && rowmask[y])
                for (int i = 0; i < ncell; i++) {
                    const struct cell *c = &cells[i];
                    if (!c->w || y < c->ay || y >= (unsigned)c->ay + c->h || c->ax + c->w > UI_ATLAS_W) continue;
                    memcpy(pool + c->off + (y - c->ay) * c->w, line + c->ax, c->w);
                }
        }
    }
    at_state = 1;
}
static int atlas_ok(void) { if (!at_state) atlas_take(); return at_state > 0; }

// ---- pixels -------------------------------------------------------------------
static inline void put(struct surf *s, int x, int y, uint32_t c, unsigned a)   // a 0..255
{
    if ((unsigned)x >= (unsigned)s->w || (unsigned)y >= (unsigned)s->h || !a) return;
    uint32_t *p = s->px + y * s->stride + x, d = *p;
    if (a >= 255) { *p = c & 0xFFFFFF; return; }
    uint32_t rb = ((c & 0xFF00FF) * a + (d & 0xFF00FF) * (255 - a)) >> 8;
    uint32_t g = ((c & 0x00FF00) * a + (d & 0x00FF00) * (255 - a)) >> 8;
    *p = (rb & 0xFF00FF) | (g & 0x00FF00);
}
static inline float sq_root(float x)
{
#if defined(__aarch64__)
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}
static inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline int ifloor(float v) { int i = (int)v; return v < (float)i ? i - 1 : i; }

// Signed distance to a rounded rect (negative inside).
static float rr_dist(float px, float py, float x, float y, float w, float h, float r)
{
    float qx = (px < x + w / 2 ? x + r - px : px - (x + w - r)), qy = (py < y + h / 2 ? y + r - py : py - (y + h - r));
    if (qx > 0 && qy > 0) return sq_root(qx * qx + qy * qy) - r;
    return (qx > qy ? qx : qy) - r;
}
// Filled rounded rect at any (fractional) position; c is 0xAARRGGBB as the
// dashboard's colours are. t > 0: an outline of that thickness instead.
static void g_shape(struct surf *s, float x, float y, float w, float h, float r, float t, uint32_t c)
{
    unsigned ca = c >> 24;
    if (w <= 0 || h <= 0 || !ca) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (t > 0 && r < t) r = t;
    int bx = ifloor(x) - 1, by = ifloor(y) - 1;
    struct su_cov k;
    su_cov_begin(&k, s, bx, by, ifloor(x + w) + 2 - bx, ifloor(y + h) + 2 - by, c);
    for (int py = by; py <= ifloor(y + h) + 1; py++)
        for (int px = bx; px <= ifloor(x + w) + 1; px++) {
            float cov;
            if (r < 0.5f && t <= 0) {            // a plain box: area coverage on each axis
                float x0 = px > x ? px : x, x1 = px + 1 < x + w ? px + 1 : x + w;
                float y0 = py > y ? py : y, y1 = py + 1 < y + h ? py + 1 : y + h;
                cov = x1 > x0 && y1 > y0 ? (x1 - x0) * (y1 - y0) : 0;
            } else {
                float d = rr_dist(px + 0.5f, py + 0.5f, x, y, w, h, r);
                cov = clamp01(0.5f - d);
                if (t > 0) cov -= clamp01(0.5f - (d + t));
            }
            if (cov > 0) su_cov_put(&k, px - bx, py - by, (unsigned)(cov * (float)ca + 0.5f));
        }
    su_cov_end(&k);
}
#define g_rrect(s, x, y, w, h, r, c)         g_shape(s, x, y, w, h, r, 0, c)
#define g_rect(s, x, y, w, h, c)             g_shape(s, x, y, w, h, 0, 0, c)
#define g_rrect_line(s, x, y, w, h, r, t, c) g_shape(s, x, y, w, h, r, t, c)

// ---- text: ugfx_text / ugfx_text_w on the atlas faces --------------------------
static unsigned next_cp(const char **sp)
{
    const unsigned char *p = (const unsigned char *)*sp;
    unsigned c = *p++;
    if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) { c = (c & 15) << 12 | (p[0] & 63) << 6 | (p[1] & 63); p += 2; }
    else if (c >= 0xC0 && c < 0xE0 && (p[0] & 0xC0) == 0x80) { c = (c & 31) << 6 | (p[0] & 63); p++; }
    *sp = (const char *)p;
    return c;
}
static const struct sfont *fallback(int face) { (void)face; return &sysui_f_small; }
static const ui_glyph_t *glyph_of(const ui_font_t *f, unsigned cp, int *slot)
{
    int i = ui_glyph_index(cp);
    if (slot_of(i) < 0) i = '?' - 32;
    *slot = slot_of(i);
    return &f->g[i];
}
static float g_text_w(int face, const char *t)
{
    if (!atlas_ok()) return (float)su_text_w(fallback(face), t);
    const ui_font_t *f = &ui_fonts[face_font[face]];
    float w = 0;
    int sl;
    while (t && *t) w += glyph_of(f, next_cp(&t), &sl)->adv64 / 64.0f + (float)f->track * f->size / 1000.0f;
    return w;
}
static float g_line(int face)
{
    return atlas_ok() ? (float)ui_fonts[face_font[face]].line : (float)fallback(face)->line;
}
// y = top of the style's line box, as ugfx_text.
static float g_text(struct surf *s, int face, float x, float y, uint32_t c, const char *t)
{
    if (!atlas_ok()) return (float)(su_text(s, fallback(face), ifloor(x + 0.5f), ifloor(y + 0.5f), t, c & 0xFFFFFF, 0) - ifloor(x + 0.5f));
    const ui_font_t *f = &ui_fonts[face_font[face]];
    float x0 = x;
    int base = ifloor(y + (f->line - (f->ascent + f->descent)) / 2.0f + f->ascent + 0.5f);
    while (t && *t) {
        int sl;
        const ui_glyph_t *g = glyph_of(f, next_cp(&t), &sl);
        const struct cell *ce = &cells[face * NG + sl];
        if (ce->w) {
            int gx = ifloor(x + 0.5f) + g->ox, gy = base + g->oy;
            const unsigned char *a = pool + ce->off;
            if (SU_REC(s)) { mdg_clip(SU_REC(s), s->w, s->h); mdg_mask(SU_REC(s), gx, gy, ce->w, ce->h, a, ce->w, c & 0xFFFFFF, 0); }
            else for (int j = 0; j < ce->h; j++)
                for (int i = 0; i < ce->w; i++) put(s, gx + i, gy + j, c, a[j * ce->w + i]);
        }
        x += g->adv64 / 64.0f + (float)f->track * f->size / 1000.0f;
    }
    return x - x0;
}

// ---- the dashboard's theme colours (ui.c theme_make) -----------------------------
// The glyphs themselves are the shared control-hint code (pin_hints.c, the
// SDK's runtime/libpin/pin_hints.c verbatim), drawn here with the atlas text.
static struct pin_hints_style gstyle(void)
{
    struct pin_hints_style st;
    pin_hints_style_default(&st, su_pal.light);
    if (!su_pal.light) {
        st.slate = TK_SLATE; st.ink = TK_INK; st.muted = TK_INK_MUTED;
        st.face[0] = TK_SUCCESS; st.face[1] = TK_ERROR; st.face[2] = TK_INFO; st.face[3] = TK_WARNING; st.on_face = TK_ON_STATUS;
    } else {
        st.slate = TK_LIGHT_SLATE; st.ink = TK_LIGHT_INK; st.muted = TK_LIGHT_INK_MUTED;
        st.face[0] = TK_LIGHT_SUCCESS_TEXT; st.face[1] = TK_LIGHT_ERROR_TEXT; st.face[2] = TK_LIGHT_INFO_TEXT; st.face[3] = TK_LIGHT_WARNING_TEXT;
        st.on_face = 0xFFFFFFFFu;
    }
    return st;
}
static void cb_rrect(void *u, float x, float y, float w, float h, float r, uint32_t c) { g_shape(u, x, y, w, h, r, 0, c); }
static void cb_ring(void *u, float x, float y, float w, float h, float r, float t, uint32_t c) { g_shape(u, x, y, w, h, r, t, c); }
static float cb_text(void *u, int face, float x, float y, uint32_t c, const char *t) { return g_text(u, face == PIN_HINTS_FACE_KEY ? F_KEY : F_CAPTION, x, y, c, t); }
static float cb_text_w(void *u, int face, const char *t) { (void)u; return g_text_w(face == PIN_HINTS_FACE_KEY ? F_KEY : F_CAPTION, t); }
static float cb_line(void *u, int face) { (void)u; return g_line(face == PIN_HINTS_FACE_KEY ? F_KEY : F_CAPTION); }
static void hints_setup(struct surf *s, struct pin_hints_draw *d, struct pin_hints_ctx *cx)
{
    d->user = s; d->rrect = cb_rrect; d->ring = cb_ring; d->text = cb_text; d->text_w = cb_text_w; d->line = cb_line;
    memset(cx, 0, sizeof *cx);
    cx->style = gstyle();
    cx->pad = sysui_input_pad();
    int sty = sysui_pad_style();
    cx->family = sty == SYSUI_PAD_PLAYSTATION ? PIN_HINT_FAMILY_PLAYSTATION : sty == SYSUI_PAD_NINTENDO ? PIN_HINT_FAMILY_NINTENDO
               : sty == SYSUI_PAD_GENERIC ? PIN_HINT_FAMILY_GENERIC : PIN_HINT_FAMILY_XBOX;
    cx->swapped = sysui_pad_swapped && sysui_pad_swapped();
}

// ---- hint rows (pin_hints_bar: glyph, 10 px, label, 36 px to the next) --------------
// A row is written "[pad|keys] Label  [pad|keys] Label ...": `pad` is what a
// pad shows (A B X Y for the south / east / west / north face button, LR the
// bumper pair, LB, RB, LT, RT, VIEW, START, "<>" the left-right arrows, Home),
// `keys` what a keyboard shows (key caps, separated by spaces). "<>" is the
// left-right arrows cap. An empty side (or an unknown pad name) leaves the
// hint out for that device.
struct hint { char pad[12], keys[20], label[32]; };

static int hint_parse(const char *spec, struct hint *h, int max)
{
    int n = 0;
    while (spec && *spec && n < max) {
        const char *o = strchr(spec, '[');
        if (!o) break;
        const char *bar = strchr(o, '|'), *cl = strchr(o, ']');
        if (!bar || !cl || bar > cl) break;
        const char *end = strchr(cl, '[');
        if (!end) end = cl + strlen(cl);
        const char *l0 = cl + 1, *l1 = end;
        while (l0 < l1 && *l0 == ' ') l0++;
        while (l1 > l0 && l1[-1] == ' ') l1--;
        struct hint *e = &h[n++];
        memset(e, 0, sizeof *e);
        size_t a = (size_t)(bar - o - 1), b = (size_t)(cl - bar - 1), c = (size_t)(l1 - l0);
        memcpy(e->pad, o + 1, a < sizeof e->pad ? a : sizeof e->pad - 1);
        memcpy(e->keys, bar + 1, b < sizeof e->keys ? b : sizeof e->keys - 1);
        memcpy(e->label, l0, c < sizeof e->label ? c : sizeof e->label - 1);
        spec = end;
    }
    return n;
}
static int pad_action(const char *t)
{
    static const struct { const char *n; int a; } m[] = {
        { "A", PIN_HINT_CONFIRM }, { "B", PIN_HINT_BACK }, { "X", PIN_HINT_ALT }, { "Y", PIN_HINT_INFO },
        { "LR", PIN_HINT_TABS }, { "LB", PIN_HINT_TAB_PREV }, { "RB", PIN_HINT_TAB_NEXT }, { "LT", PIN_HINT_LT }, { "RT", PIN_HINT_RT },
        { "VIEW", PIN_HINT_OPTIONS }, { "START", PIN_HINT_MENU }, { "<>", PIN_HINT_LEFT_RIGHT }, { "^v", PIN_HINT_UP_DOWN }, { "Home", PIN_HINT_HOME } };
    if (!t[0]) return PIN_HINT_KEYS_ONLY;
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcmp(t, m[i].n)) return m[i].a;
    return PIN_HINT_KEYS_ONLY;
}

int su_hint_row(struct surf *s, int x0, int cy, int xmax, const char *spec)
{
    struct hint h[6];
    struct pin_hint ph[6];
    int n = hint_parse(spec, h, 6);
    struct pin_hints_draw d;
    struct pin_hints_ctx cx;
    hints_setup(s, &d, &cx);
    for (int i = 0; i < n; i++) { ph[i].action = pad_action(h[i].pad); ph[i].label = h[i].label; ph[i].keys = h[i].keys; }
    return ifloor(pin_hints_bar(&d, &cx, (float)x0, (float)cy, ph, n, 0, xmax > x0 ? (float)(xmax - x0) : 0) + 0.5f);
}

// One bumper (the tab strip's ends): the pad's pill, or the keyboard's key.
int su_hint_bumper(struct surf *s, int x, int cy, int right)
{
    struct pin_hints_draw d;
    struct pin_hints_ctx cx;
    hints_setup(s, &d, &cx);
    int a = right ? PIN_HINT_TAB_NEXT : PIN_HINT_TAB_PREV;
    float w = pin_hints_glyph(&d, &cx, 0, (float)cy, a, 0, 0);
    if (right) x -= ifloor(w + 0.5f);
    pin_hints_glyph(&d, &cx, (float)x, (float)cy, a, 0, 1);
    return ifloor(w + 0.5f);
}

// ---- which input the hints follow (sysui_int.h) -----------------------------------
int su_follow_input(struct su_follow *f, int kb_any, int pad_any)
{
    kb_any = kb_any != 0; pad_any = pad_any != 0;
    if (kb_any && !f->kb_was) f->pad = 0;
    if (pad_any && !f->pad_was) f->pad = 1;          // both in one frame: the pad, as on the dashboard
    f->kb_was = kb_any; f->pad_was = pad_any;
    return f->pad;
}

int su_stick_pushed(int *held, int lx, int ly)
{
    int ax = lx < 0 ? -lx : lx, ay = ly < 0 ? -ly : ly, m = ax > ay ? ax : ay;
    if (m > SU_STICK_ON) *held = 1;
    else if (m < SU_STICK_OFF) *held = 0;
    return *held;
}
