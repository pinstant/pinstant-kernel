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
#include "sysui_int.h"
#include "../ui/ui_atlas.h"
#include "../ui/ui_tokens.h"

#define SU_GLYPH_MIRROR_SHA256 "add8fcc42e666a2f1cc2a7289d5660a0f85f0efbdebc2605261b40e3752d7f15"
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
    for (int py = ifloor(y) - 1; py <= ifloor(y + h) + 1; py++)
        for (int px = ifloor(x) - 1; px <= ifloor(x + w) + 1; px++) {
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
            if (cov > 0) put(s, px, py, c, (unsigned)(cov * (float)ca + 0.5f));
        }
}
#define g_rrect(s, x, y, w, h, r, c)         g_shape(s, x, y, w, h, r, 0, c)
#define g_rect(s, x, y, w, h, c)             g_shape(s, x, y, w, h, 0, 0, c)
#define g_rrect_line(s, x, y, w, h, r, t, c) g_shape(s, x, y, w, h, r, t, c)

// The atlas cross, 24 px drawn at `size` (bilinear, as the GPU samples it).
static void g_cross(struct surf *s, float x, float y, float size, uint32_t c)
{
    const struct cell *ce = &cells[NFACE * NG];
    if (!atlas_ok() || !ce->w) {                 // no atlas: two strokes
        for (int i = 0; i <= 28; i++) {
            float t = i / 28.0f, d = 5 + (size - 10) * t;
            g_rect(s, x + d - 1.25f, y + d - 1.25f, 2.5f, 2.5f, c);
            g_rect(s, x + size - d - 1.25f, y + d - 1.25f, 2.5f, 2.5f, c);
        }
        return;
    }
    const unsigned char *a = pool + ce->off;
    float k = CROSS_N / size;
    for (int py = ifloor(y); py <= ifloor(y + size); py++)
        for (int px = ifloor(x); px <= ifloor(x + size); px++) {
            float u = (px + 0.5f - x) * k - 0.5f, v = (py + 0.5f - y) * k - 0.5f;
            if (u < -1 || v < -1 || u > CROSS_N || v > CROSS_N) continue;
            int u0 = ifloor(u), v0 = ifloor(v);
            float fu = u - u0, fv = v - v0, acc = 0;
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    int uu = u0 + i, vv = v0 + j;
                    if (uu < 0 || vv < 0 || uu >= CROSS_N || vv >= CROSS_N) continue;
                    acc += a[vv * CROSS_N + uu] * (i ? fu : 1 - fu) * (j ? fv : 1 - fv);
                }
            put(s, px, py, c, (unsigned)(acc + 0.5f));
        }
}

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
            for (int j = 0; j < ce->h; j++)
                for (int i = 0; i < ce->w; i++) put(s, gx + i, gy + j, c, a[j * ce->w + i]);
        }
        x += g->adv64 / 64.0f + (float)f->track * f->size / 1000.0f;
    }
    return x - x0;
}
static void g_text_c(struct surf *s, int face, float cx, float y, uint32_t c, const char *t)
{
    g_text(s, face, cx - g_text_w(face, t) / 2, y, c, t);
}

// ---- the dashboard's theme colours (ui.c theme_make) -----------------------------
struct gcol { uint32_t slate, ink, muted, face[4], on_status; };
static struct gcol gcols(void)
{
    if (!su_pal.light)
        return (struct gcol){ TK_SLATE, TK_INK, TK_INK_MUTED, { TK_SUCCESS, TK_ERROR, TK_INFO, TK_WARNING }, TK_ON_STATUS };
    return (struct gcol){ TK_LIGHT_SLATE, TK_LIGHT_INK, TK_LIGHT_INK_MUTED,
                          { TK_LIGHT_SUCCESS_TEXT, TK_LIGHT_ERROR_TEXT, TK_LIGHT_INFO_TEXT, TK_LIGHT_WARNING_TEXT }, 0xFFFFFFFFu };
}

// ---- ui.c key_cap ------------------------------------------------------------------
static float key_cap(struct surf *s, float x, float cy, const char *k, int draw)
{
    float kw = 16 + g_text_w(F_KEY, k);
    if (kw < 34) kw = 34;
    if (draw) {
        struct gcol c = gcols();
        g_rrect(s, x, cy - 17, kw, 34, 8, c.slate);
        g_rect(s, x + 6, cy + 14, kw - 12, 3, 0x59000000u);       // inset 0 -3px shade
        g_text_c(s, F_KEY, x + kw / 2, cy - g_line(F_KEY) / 2 - 1, c.ink, k);
    }
    return kw;
}

// ---- ui.c pad_glyph ----------------------------------------------------------------
// PB_LB / PB_RB are one half of the dashboard's bumper pair, for the places
// the mini-dash names a single bumper.
enum { PB_SOUTH, PB_EAST, PB_WEST, PB_NORTH, PB_BUMPERS, PB_VIEW, PB_NONE, PB_LB, PB_RB };
static float pad_glyph(struct surf *s, float x, float cy, int b, int sty, int draw)
{
    struct gcol c = gcols();
    if (b == PB_BUMPERS || b == PB_LB || b == PB_RB) {
        float w = 0;
        static const char *xb[2] = { "LB", "RB" }, *nb[2] = { "L", "R" }, *pb[2] = { "L1", "R1" };
        const char *const *bl = sty == SYSUI_PAD_NINTENDO ? nb : sty == SYSUI_PAD_PLAYSTATION ? pb : xb;
        for (int i = b == PB_RB; i < (b == PB_LB ? 1 : 2); i++) {
            float pw = 16 + g_text_w(F_KEY, bl[i]);
            if (draw) {
                g_rrect(s, x + w, cy - 14, pw, 28, 14, c.slate);
                g_text_c(s, F_KEY, x + w + pw / 2, cy - g_line(F_KEY) / 2 - 1, c.ink, bl[i]);
            }
            w += pw + (i || b != PB_BUMPERS ? 0 : 6);
        }
        return w;
    }
    if (b == PB_VIEW) {
        if (draw) {
            g_rrect(s, x, cy - 13, 34, 26, 13, c.slate);
            if (sty == SYSUI_PAD_NINTENDO) g_rrect(s, x + 10, cy - 1.5f, 14, 3, 1.5f, c.ink);           // minus
            else if (sty == SYSUI_PAD_PLAYSTATION)
                for (int i = 0; i < 3; i++) g_rrect(s, x + 10, cy - 6 + i * 5, 14, 2.5f, 1.25f, c.ink);   // options lines
            else {
                g_rrect_line(s, x + 10, cy - 6, 10, 8, 2, 2, c.ink);       // two small overlapping windows
                g_rrect_line(s, x + 14, cy - 2, 10, 8, 2, 2, c.ink);
            }
        }
        return 34;
    }
    if (b < PB_BUMPERS && sysui_pad_swapped && sysui_pad_swapped()) b ^= 1;   // Nintendo layout: A is the east button
    if (sty == SYSUI_PAD_PLAYSTATION) {
        if (draw) {
            float cx = x + 17;
            g_rrect(s, x, cy - 17, 34, 34, 17, c.slate);
            g_rect(s, x + 9, cy + 14, 16, 3, 0x40000000u);
            if (b == PB_SOUTH) g_cross(s, cx - 11, cy - 11, 22, c.ink);                          // cross
            else if (b == PB_EAST) g_rrect_line(s, cx - 8, cy - 8, 16, 16, 8, 2.5f, c.ink);     // circle
            else if (b == PB_WEST) g_rrect_line(s, cx - 7, cy - 7, 14, 14, 1.5f, 2.5f, c.ink);  // square
            else {                                                                             // triangle, from short strokes
                float top = cy - 8, bot = cy + 6, hw = 8.5f;
                for (int i = 0; i <= 12; i++) {
                    float t = i / 12.0f, yy = top + (bot - top) * t, dx = hw * t;
                    g_rect(s, cx - dx - 1.25f, yy - 1.25f, 2.5f, 2.5f, c.ink);
                    g_rect(s, cx + dx - 1.25f, yy - 1.25f, 2.5f, 2.5f, c.ink);
                }
                g_rect(s, cx - hw - 1.25f, bot - 1.25f, 2 * hw + 2.5f, 2.5f, c.ink);
            }
        }
        return 34;
    }
    static const char *xl[4] = { "A", "B", "X", "Y" }, *nl[4] = { "B", "A", "Y", "X" };
    if (draw) {
        int nin = sty == SYSUI_PAD_NINTENDO;
        g_rrect(s, x, cy - 17, 34, 34, 17, nin ? c.slate : c.face[b]);
        g_rect(s, x + 9, cy + 14, 16, 3, 0x40000000u);
        g_text_c(s, F_KEY, x + 17, cy - g_line(F_KEY) / 2 - 1, nin ? c.ink : c.on_status, (nin ? nl : xl)[b]);
    }
    return 34;
}

// ---- hint rows (ui.c draw_hints: glyph, 10 px, label, 36 px to the next) ------------
// A row is written "[pad|keys] Label  [pad|keys] Label ...": `pad` is what a
// pad shows (A B X Y for the south / east / west / north face button, LR the
// bumper pair, LB, RB, VIEW; anything else is a key cap with that text, as
// the dashboard keeps the arrows), `keys` what a keyboard shows (key caps,
// separated by spaces). "<>" is the left-right arrows cap. An empty side
// leaves the hint out for that device.
#define HINT_GAP 10
#define HINT_SEP 36
#define HINT_SEP_MIN 14
#define CAP_GAP 6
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
static int pad_button(const char *t)
{
    static const struct { const char *n; int b; } m[] = {
        { "A", PB_SOUTH }, { "B", PB_EAST }, { "X", PB_WEST }, { "Y", PB_NORTH },
        { "LR", PB_BUMPERS }, { "LB", PB_LB }, { "RB", PB_RB }, { "VIEW", PB_VIEW } };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcmp(t, m[i].n)) return m[i].b;
    return -1;
}
static const char *cap_text(const char *k) { return !strcmp(k, "<>") ? "\xE2\x86\x90\xE2\x86\x92" : k; }
// The caps of a space-separated list.
static float caps(struct surf *s, float x, float cy, const char *keys, int draw)
{
    float w = 0;
    char k[20];
    while (*keys) {
        size_t n = 0;
        while (keys[n] && keys[n] != ' ') n++;
        if (n) {
            memcpy(k, keys, n < sizeof k ? n : sizeof k - 1); k[n < sizeof k ? n : sizeof k - 1] = 0;
            if (w > 0) w += CAP_GAP;
            w += key_cap(s, x + w, cy, cap_text(k), draw);
        }
        keys += n + (keys[n] == ' ');
    }
    return w;
}
static float hint_glyph(struct surf *s, float x, float cy, const struct hint *h, int pad, int sty, int draw)
{
    if (!pad) return caps(s, x, cy, h->keys, draw);
    int b = pad_button(h->pad);
    return b >= 0 ? pad_glyph(s, x, cy, b, sty, draw) : caps(s, x, cy, h->pad, draw);
}

int su_hint_row(struct surf *s, int x0, int cy, int xmax, const char *spec)
{
    struct hint h[6];
    int n = hint_parse(spec, h, 6), pad = sysui_input_pad(), sty = sysui_pad_style(), shown = 0;
    float gw[6], total = 0;
    for (int i = 0; i < n; i++) {
        gw[i] = (pad ? h[i].pad : h[i].keys)[0] ? hint_glyph(s, 0, (float)cy, &h[i], pad, sty, 0) : 0;
        if (gw[i] <= 0) continue;
        total += gw[i] + HINT_GAP + g_text_w(F_CAPTION, h[i].label);
        shown++;
    }
    float sep = HINT_SEP;                        // the dashboard's spacing; closed up only if the panel is too narrow
    if (shown > 1 && xmax > x0 && total + sep * (shown - 1) > xmax - x0) {
        sep = ((float)(xmax - x0) - total) / (shown - 1);
        if (sep < HINT_SEP_MIN) sep = HINT_SEP_MIN;
    }
    struct gcol c = gcols();
    float x = (float)x0;
    for (int i = 0; i < n; i++) {
        if (gw[i] <= 0) continue;
        hint_glyph(s, x, (float)cy, &h[i], pad, sty, 1);
        x += gw[i] + HINT_GAP;
        x += g_text(s, F_CAPTION, x, cy - g_line(F_CAPTION) / 2, c.muted, h[i].label);
        x += sep;
    }
    return ifloor(x - sep + 0.5f);
}

// One bumper (the tab strip's ends): the pad's pill, or the keyboard's key.
int su_hint_bumper(struct surf *s, int x, int cy, int right)
{
    int pad = sysui_input_pad(), sty = sysui_pad_style();
    float w = pad ? pad_glyph(s, 0, (float)cy, right ? PB_RB : PB_LB, sty, 0) : key_cap(s, 0, (float)cy, right ? "E" : "Q", 0);
    if (right) x -= ifloor(w + 0.5f);
    if (pad) pad_glyph(s, (float)x, (float)cy, right ? PB_RB : PB_LB, sty, 1);
    else key_cap(s, (float)x, (float)cy, right ? "E" : "Q", 1);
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
