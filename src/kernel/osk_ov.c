// osk_ov.c - the OS on-screen keyboard (osk_ov.h, docs/on-screen-keyboard.md).
// One ARGB plane on HVS overlay slot 9, painted by the CPU only when
// something changed (a key, the text, the hints' device), no GPU job, no
// allocation. The state and every edit are in osk_core.c; this file takes
// the input (pads, keyboards, the pointer), paints and serves OSK1.
// GPL-2.0-or-later.
#include "osk_ov.h"
#include "osk_core.h"
#include "osk_font.h"
#include "hvs.h"
#include "sysui_draw.h"
#include "pin_hints.h"
#include "inputhint.h"
#include "gamepad.h"
#include "pin_abi.h"                    // PIN_E_*
#include <string.h>

void dcache_clean_range(const void *, unsigned long);


// The panel's two buffers (2 x 4 MB) live in a fixed range of cached RAM
// claimed in PLATFORM_PLAN.md 1a, 0x2CA0_0000..0x2D1F_FFFF, as the guide
// panel's do (the kernel image has no room to spare). Redrawn from state.
#ifdef HOST
static uint32_t __attribute__((aligned(64))) pixels_mem[2][OSK_PANEL_WMAX * OSK_PANEL_HMAX];
#define pixels_at(i) (pixels_mem[i])
#else
#define OSK_PANEL_MEM_ADDR  0x2CA00000UL
#define OSK_PANEL_MEM_BYTES 0x00800000UL
#define pixels_at(i) ((uint32_t *)(OSK_PANEL_MEM_ADDR + (unsigned long)(i) * (OSK_PANEL_MEM_BYTES / 2)))
_Static_assert((unsigned long)OSK_PANEL_WMAX * OSK_PANEL_HMAX * 4 <= OSK_PANEL_MEM_BYTES / 2, "the keyboard range holds both buffers");
#endif

// ---- geometry (1080p screen space) ----------------------------------------------
#define KW    84                       // a key
#define KH    64
#define KG    8                        // gap
#define HALF  ((KW + KG) / 2)          // a grid half-unit
#define GRIDW (OSK_GRID_W * HALF - KG)
#define PADX  36
#define PADT  20
#define TITLE_H 40
#define PREV_H  76
#define HINT_H  56
#define PANEL_W (GRIDW + 2 * PADX)

static struct osk_core C;
static struct {
    const void *owner;                 // the program whose keyboard it is (0 = none)
    int open;                          // the panel is up (not finished)
    int on_screen, buffer, x, y, w, h, painted;
    int pending;                       // the plane changed since the last display-list build
    uint32_t hint_gen;
    int pad;                           // hints for a pad
    struct pin_input_hint hint;
    uint64_t last_build, rep_t;
    uint32_t rep_cmd;
    int stick_dir;
    int px, py;                        // the pointer last seen
} S;
static int active;                     // pads / keys are taken (read on other cores: atomics)

// ---- drawing on the ARGB panel (straight alpha) ------------------------------------
struct canvas { uint32_t *px; int w, h; };

static inline void over(uint32_t *d, uint32_t rgb, unsigned a)   // a 0..255
{
    if (!a) return;
    uint32_t D = *d;
    unsigned da = D >> 24;
    if (a == 255 || !da) { *d = (uint32_t)a << 24 | (rgb & 0xFFFFFF); return; }
    unsigned k = da * (255 - a) / 255, oa = a + k;
    unsigned r = (((rgb >> 16) & 255) * a + ((D >> 16) & 255) * k) / oa;
    unsigned g = (((rgb >> 8) & 255) * a + ((D >> 8) & 255) * k) / oa;
    unsigned b = ((rgb & 255) * a + (D & 255) * k) / oa;
    *d = oa << 24 | r << 16 | g << 8 | b;
}

static void put(struct canvas *c, int x, int y, uint32_t argb, unsigned cov)
{
    if (x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    over(&c->px[y * c->w + x], argb, (argb >> 24) * cov / 255);
}

static int isqrt_(int v) { int r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }

// Rounded rectangle, anti-aliased corners. t > 0: only a ring t px thick.
static void shape(struct canvas *c, int x, int y, int w, int h, int r, int t, uint32_t argb)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= c->h) continue;
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < 0 || xx >= c->w) continue;
            // distance from the edge, in 1/16 px (corners: from the arc)
            int cx = i < r ? r - i : i >= w - r ? i - (w - r - 1) : 0;
            int cy = j < r ? r - j : j >= h - r ? j - (h - r - 1) : 0;
            int inside;                           // 16ths of a pixel inside the outline
            if (cx && cy) {
                int d2 = (cx * 16 - 8) * (cx * 16 - 8) + (cy * 16 - 8) * (cy * 16 - 8);
                inside = r * 16 - isqrt_(d2);
            } else {
                int e = i < j ? i : j;
                if (w - 1 - i < e) e = w - 1 - i;
                if (h - 1 - j < e) e = h - 1 - j;
                inside = e * 16 + 8;
            }
            unsigned cov = inside >= 8 ? 255 : inside <= -8 ? 0 : (unsigned)(inside + 8) * 255 / 16;
            if (t > 0 && inside > t * 16 - 8) {
                int in2 = t * 16 + 8 - inside;
                unsigned c2 = in2 >= 16 ? 255 : in2 <= 0 ? 0 : (unsigned)in2 * 255 / 16;
                if (c2 < cov) cov = c2;
            }
            if (cov) over(&c->px[yy * c->w + xx], argb, (argb >> 24) * cov / 255);
        }
    }
}

static const struct osk_glyph *glyph(const struct osk_face *f, unsigned cp)
{
    int lo = 0, hi = OSK_NCODES - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (osk_codes[m] == cp) return &f->g[m];
        if (osk_codes[m] < cp) lo = m + 1; else hi = m - 1;
    }
    return &f->g['?' - 32];
}

static int text_w(const struct osk_face *f, const char *s)
{
    int w = 0, n;
    while (*s) { w += glyph(f, osk_utf8_dec(s, &n))->adv; s += n; }
    return w;
}

// y = the top of the line box; returns the end x
static int text(struct canvas *c, const struct osk_face *f, int x, int y, const char *s, uint32_t argb)
{
    int n;
    while (*s) {
        const struct osk_glyph *g = glyph(f, osk_utf8_dec(s, &n));
        s += n;
        const unsigned char *m = f->px + g->off;
        for (int j = 0; j < g->h; j++)
            for (int i = 0; i < g->w; i++)
                if (m[j * g->w + i]) put(c, x + g->ox + i, y + g->oy + j, argb, m[j * g->w + i]);
        x += g->adv;
    }
    return x;
}

// A triangle pointing left (dir -1) or right, centred on (cx, cy), 4x4 samples.
static void arrow(struct canvas *c, int cx, int cy, int dir, int s, uint32_t argb)
{
    for (int j = -s; j <= s; j++)
        for (int i = -s; i <= s; i++) {
            int hit = 0;
            for (int sj = 0; sj < 4; sj++)
                for (int si = 0; si < 4; si++) {
                    float fx = i + (si + 0.5f) / 4 - 0.5f, fy = j + (sj + 0.5f) / 4 - 0.5f;
                    float u = dir < 0 ? -fx : fx;                   // u from -s/2 .. s/2 across
                    float half = (s * 0.5f - u) * 0.9f;             // the point at u = s/2
                    if (u >= -s * 0.5f && u <= s * 0.5f && fy >= -half && fy <= half) hit++;
                }
            if (hit) put(c, cx + i, cy + j, argb, (unsigned)hit * 255 / 16);
        }
}

// ---- colours (the theme the mini-dash uses) ----------------------------------------
#define A(a, rgb) ((uint32_t)(a) << 24 | ((rgb) & 0xFFFFFF))
static uint32_t col_panel(void) { return su_pal.light ? A(0xE6, 0xF4F1F6) : A(0xE0, 0x17141C); }
static uint32_t col_key(void)   { return su_pal.light ? A(0xFF, 0xFFFFFF) : A(0x26, 0xFFFFFF); }
static uint32_t col_fn(void)    { return su_pal.light ? A(0xFF, 0xE4DFE8) : A(0x14, 0xFFFFFF); }
static uint32_t col_rim(void)   { return su_pal.light ? A(0x30, 0x000000) : A(0x21, 0xFFFFFF); }
static uint32_t col_ink(void)   { return A(0xFF, su_pal.text); }
static uint32_t col_dim(void)   { return A(0xFF, su_pal.text_dim); }
static uint32_t col_acc(void)   { return A(0xFF, su_pal.accent); }
static uint32_t col_acc_hi(void){ return A(0xFF, su_pal.accent_hi); }
static uint32_t col_on_acc(void){ return A(0xFF, su_pal.on_accent); }
static uint32_t col_lit(void)   { return A(0x57, su_pal.accent_hi); }
static uint32_t col_well(void)  { return su_pal.light ? A(0xFF, 0xFFFFFF) : A(0xB0, 0x0D0B10); }

// ---- the control hints (pin_hints.c) on the panel ----------------------------------
static int ri(float v) { return (int)(v + (v < 0 ? -0.5f : 0.5f)); }
static const struct osk_face *hface(int f) { return f == PIN_HINTS_FACE_KEY ? &OSK_F_CAP : &OSK_F_LABEL; }
static void cb_rrect(void *u, float x, float y, float w, float h, float r, uint32_t c) { shape(u, ri(x), ri(y), ri(w), ri(h), ri(r), 0, c); }
static void cb_ring(void *u, float x, float y, float w, float h, float r, float t, uint32_t c) { shape(u, ri(x), ri(y), ri(w), ri(h), ri(r), t < 1 ? 1 : ri(t), c); }
static float cb_text(void *u, int f, float x, float y, uint32_t c, const char *t) { return (float)(text(u, hface(f), ri(x), ri(y), t, c) - ri(x)); }
static float cb_text_w(void *u, int f, const char *t) { (void)u; return (float)text_w(hface(f), t); }
static float cb_line(void *u, int f) { (void)u; return (float)hface(f)->line; }

static void hints(struct canvas *c, int cx, int cy)
{
    struct pin_hints_draw d = { c, cb_rrect, cb_ring, cb_text, cb_text_w, cb_line };
    struct pin_hints_ctx cx_;
    pin_hints_ctx_init(&cx_, &S.hint, su_pal.light);
    const char *page = C.kind == PIN_OSK_NUMBER ? "" : 0;
    struct pin_hint h[8];
    int n = 0;
    h[n++] = (struct pin_hint){ PIN_HINT_BACK, "Delete", "" };
    if (C.kind != PIN_OSK_NUMBER) {
        h[n++] = (struct pin_hint){ PIN_HINT_INFO, "Space", "" };
        h[n++] = (struct pin_hint){ PIN_HINT_ALT, C.shift == 2 ? "Caps" : "Shift", "" };
    }
    h[n++] = (struct pin_hint){ PIN_HINT_TABS, "Cursor", "<>" };
    if (!page) h[n++] = (struct pin_hint){ PIN_HINT_PAGE, "Page", "" };
    h[n++] = (struct pin_hint){ PIN_HINT_MENU, C.kind == PIN_OSK_SEARCH ? "Search" : "Done", "Enter" };
    h[n++] = (struct pin_hint){ PIN_HINT_OPTIONS, "Cancel", "Esc" };
    float w = pin_hints_bar_ex(&d, &cx_, 0, (float)cy, h, n, 0, (float)(PANEL_W - 2 * PADX), 0);
    pin_hints_bar_ex(&d, &cx_, (float)cx - w / 2, (float)cy, h, n, 0, (float)(PANEL_W - 2 * PADX), 1);
}

// ---- layout --------------------------------------------------------------------------
static int preview_on(void) { return (C.flags & PIN_OSK_F_PREVIEW) != 0; }
static int grid_y(void) { return PADT + TITLE_H + (preview_on() ? PREV_H : 0); }
static int panel_h(void) { return grid_y() + C.g.nrows * (KH + KG) - KG + 12 + HINT_H; }
static void key_rect(int r, int i, int *x, int *y, int *w)
{
    const struct osk_key *k = &C.g.r[r].k[i];
    *x = PADX + k->x * HALF;
    *y = grid_y() + r * (KH + KG);
    *w = k->w * HALF - KG;
}

// ---- painting --------------------------------------------------------------------------
static void paint_key(struct canvas *c, int r, int i)
{
    const struct osk_key *k = &C.g.r[r].k[i];
    int x, y, w;
    key_rect(r, i, &x, &y, &w);
    int f = r == C.row && i == C.col;
    int fn = k->act != OSK_A_CHAR;
    int lit = (k->act == OSK_A_SHIFT && C.shift) || (k->act == OSK_A_SHOW && C.show);
    uint32_t bg = f ? col_acc() : k->act == OSK_A_DONE || lit ? col_lit() : fn ? col_fn() : col_key();
    if (f) shape(c, x - 5, y - 5, w + 10, KH + 10, 17, 3, col_acc_hi());
    shape(c, x, y, w, KH, 12, 0, bg);
    if (!f && !su_pal.light) shape(c, x, y, w, KH, 12, 1, A(0x14, 0xFFFFFF));
    uint32_t ink = f ? col_on_acc() : col_ink();
    if (k->act == OSK_A_LEFT || k->act == OSK_A_RIGHT) { arrow(c, x + w / 2, y + KH / 2, k->act == OSK_A_LEFT ? -1 : 1, 18, ink); return; }
    char l[24];
    osk_key_label(&C, k, l, sizeof l);
    const struct osk_face *fc = k->act == OSK_A_CHAR && osk_chars(l) == 1 ? &OSK_F_KEY : &OSK_F_LABEL;
    int tw = text_w(fc, l);
    text(c, fc, x + (w - tw) / 2, y + (KH - fc->line) / 2, l, ink);
    if (k->act == OSK_A_SHIFT && C.shift == 2) shape(c, x + (w - tw) / 2, y + KH - 14, tw, 3, 1, 0, ink);   // caps: underlined
}

// What the preview shows: the line the cursor is on (masked for passwords)
// and where the cursor is in it.
static void preview_text(char *o, int cap, int *cur_at)
{
    int ls = C.cur;
    while (ls > 0 && C.text[ls - 1] != '\n') ls--;
    int n = 0, i = ls;
    *cur_at = -1;
    while (i <= C.len && C.text[i] != '\n') {
        if (i == C.cur) *cur_at = n;
        if (i == C.len) break;
        int k;
        osk_utf8_dec(C.text + i, &k);
        if (C.kind == PIN_OSK_PASSWORD && !C.show) {
            if (n + 3 >= cap) break;
            n += osk_utf8_enc(0x2022, o + n);
        } else {
            if (n + k >= cap) break;
            memcpy(o + n, C.text + i, (size_t)k); n += k;
        }
        i += k;
    }
    o[n] = 0;
    if (*cur_at < 0) *cur_at = n;
}

static void paint(void)
{
    int w = PANEL_W, h = panel_h();
    S.buffer ^= 1;
    uint32_t *px = pixels_at(S.buffer);
    struct canvas cv = { px, w, h };
    memset(px, 0, (size_t)w * (size_t)h * 4);
    shape(&cv, 0, 0, w, h, 28, 0, col_panel());
    shape(&cv, 0, 0, w, h, 28, 1, col_rim());
    // heading: the title, and how much is left when the limit is short
    text(&cv, &OSK_F_LABEL, PADX, PADT + 4, C.title[0] ? C.title : C.kind == PIN_OSK_PASSWORD ? "Password" : "Type", col_dim());
    if (C.maxch < 255) {
        char b[24]; int n = 0, v = osk_chars(C.text), m = C.maxch;
        char t[8]; int k = 0;
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) b[n++] = t[--k];
        b[n++] = ' '; b[n++] = '/'; b[n++] = ' ';
        do { t[k++] = (char)('0' + m % 10); m /= 10; } while (m);
        while (k) b[n++] = t[--k];
        b[n] = 0;
        text(&cv, &OSK_F_LABEL, w - PADX - text_w(&OSK_F_LABEL, b), PADT + 4, b, col_dim());
    }
    if (preview_on()) {
        int fy = PADT + TITLE_H, fh = PREV_H - 14, fx = PADX, fw = GRIDW;
        shape(&cv, fx, fy, fw, fh, 14, 0, col_well());
        shape(&cv, fx, fy, fw, fh, 14, 2, col_acc_hi());
        char t[PIN_OSK_TEXT_MAX + 512];
        int at;
        preview_text(t, sizeof t, &at);
        char save = t[at]; t[at] = 0;
        int cw = text_w(&OSK_F_FIELD, t);
        t[at] = save;
        int room = fw - 48, sx = cw > room ? cw - room : 0;   // keep the cursor in view
        int tx = fx + 22 - sx, ty = fy + (fh - OSK_F_FIELD.line) / 2;
        // draw, skipping glyphs left of the field
        const char *s = t;
        int x = tx, n;
        while (*s) {
            const struct osk_glyph *g = glyph(&OSK_F_FIELD, osk_utf8_dec(s, &n));
            if (x + g->adv > fx + 10 && x < fx + fw - 10) {
                char one[5]; memcpy(one, s, (size_t)n); one[n] = 0;
                text(&cv, &OSK_F_FIELD, x, ty, one, col_ink());
            }
            x += g->adv; s += n;
        }
        shape(&cv, tx + cw + 1, fy + 14, 3, fh - 28, 1, 0, col_acc_hi());   // the cursor
        volatile char *z = t; for (size_t i = 0; i < sizeof t; i++) z[i] = 0;
    }
    for (int r = 0; r < C.g.nrows; r++)
        for (int i = 0; i < C.g.r[r].n; i++) paint_key(&cv, r, i);
    hints(&cv, w / 2, h - HINT_H / 2 - 8);
    dcache_clean_range(px, (unsigned long)w * (unsigned long)h * 4);
    S.w = w; S.h = h;
    S.painted = 1;
}

static void plane_off(void)
{
    if (S.on_screen) { hvs_set_overlay(OSK_OV_SLOT, 0, 0, 0, 0, 0, 0); S.pending = 1; }
    S.on_screen = 0;
}

static void plane_on(void)
{
    unsigned sw = 0, sh = 0;
    hvs_screen_size(&sw, &sh);
    if (!sw || !sh) { sw = 1920; sh = 1080; }
    int x = ((int)sw - S.w) / 2, y = (int)sh - S.h - OSK_MARGIN_B;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    hvs_set_overlay_argb(OSK_OV_SLOT, 1);
    hvs_set_overlay(OSK_OV_SLOT, pixels_at(S.buffer), (unsigned)S.w, (unsigned)S.h, (unsigned)S.w * 4, x, y);
    S.x = x; S.y = y; S.on_screen = 1; S.pending = 1;
}

// ---- input ----------------------------------------------------------------------------
#define PADS 8
static uint32_t pad_prev[PADS], pad_eaten[PADS], pad_held[PADS], press_acc;
static int16_t pad_lx[PADS], pad_ly[PADS];
#define BIT(b) (1u << (b))

uint32_t osk_ov_pad(int slot, uint32_t buttons, int16_t *axes, int naxes)
{
    if (slot < 0 || slot >= PADS) return buttons;
    int a = __atomic_load_n(&active, __ATOMIC_ACQUIRE);
    if (!a) {
        pad_prev[slot] = buttons;
        if (!pad_eaten[slot]) return buttons;              // the usual case
        pad_eaten[slot] &= buttons;                        // released: theirs again
        return buttons & ~pad_eaten[slot];
    }
    uint32_t nw = buttons & ~pad_prev[slot];
    pad_prev[slot] = buttons;
    if (nw) __atomic_fetch_or(&press_acc, nw, __ATOMIC_RELEASE);
    __atomic_store_n(&pad_held[slot], buttons, __ATOMIC_RELEASE);
    if (naxes > PAD_AX_LY) {
        __atomic_store_n(&pad_lx[slot], axes[PAD_AX_LX], __ATOMIC_RELAXED);
        __atomic_store_n(&pad_ly[slot], axes[PAD_AX_LY], __ATOMIC_RELAXED);
    }
    for (int i = 0; i < naxes; i++) axes[i] = 0;
    pad_eaten[slot] = buttons & ~BIT(PAD_GUIDE);
    return buttons & BIT(PAD_GUIDE);
}

// Keys typed while it is up: a small ring from usbhid_poll to the service.
#define KQ 32
static uint16_t kq[KQ];                                    // usage | mods << 8
static uint32_t kq_head, kq_tail;
static unsigned char k_prev[8], k_eaten[32];
static int k_any;

static int os_key(unsigned u) { return u < 0x04 || u == 0x4A || u >= 0x66; }   // Home, media / volume / F13+: the OS's

void osk_ov_kbd(unsigned char *r)
{
    int a = __atomic_load_n(&active, __ATOMIC_ACQUIRE);
    if (!a && !k_any) { memcpy(k_prev, r, 8); return; }
    for (int i = 2; i < 8; i++) {
        unsigned u = r[i];
        if (os_key(u)) continue;
        int was = 0;
        for (int j = 2; j < 8; j++) if (k_prev[j] == u) was = 1;
        if (a && !was) {
            uint32_t h = __atomic_load_n(&kq_head, __ATOMIC_RELAXED);
            if (h - __atomic_load_n(&kq_tail, __ATOMIC_ACQUIRE) < KQ) {
                kq[h % KQ] = (uint16_t)(u | (unsigned)r[0] << 8);
                __atomic_store_n(&kq_head, h + 1, __ATOMIC_RELEASE);
            }
        }
        if (a) k_eaten[u >> 3] |= (unsigned char)(1u << (u & 7));
    }
    memcpy(k_prev, r, 8);
    // taken keys stay out of the report until they are released
    k_any = 0;
    for (unsigned u = 0; u < 256; u++) {
        if (!(k_eaten[u >> 3] & (1u << (u & 7)))) continue;
        int held = 0;
        for (int i = 2; i < 8; i++) if (r[i] == u) held = 1;
        if (!held) { k_eaten[u >> 3] &= (unsigned char)~(1u << (u & 7)); continue; }
        k_any = 1;
    }
    int o = 2;
    for (int i = 2; i < 8; i++) {
        unsigned u = r[i];
        if (u && (k_eaten[u >> 3] & (1u << (u & 7)))) continue;
        r[o++] = (unsigned char)u;
    }
    while (o < 8) r[o++] = 0;
}

// ---- the service: input in, events out, painting -----------------------------------
#define REP_DELAY 380000
#define REP_RATE   70000
static int pad_cmd(int b)
{
    switch (b) {
    case PAD_UP: return OSK_C_UP;
    case PAD_DOWN: return OSK_C_DOWN;
    case PAD_LEFT: return OSK_C_LEFT;
    case PAD_RIGHT: return OSK_C_RIGHT;
    case PAD_A: return OSK_C_PRESS;
    case PAD_B: return OSK_C_BKSP;
    case PAD_Y: return OSK_C_SPACE;
    case PAD_X: return OSK_C_SHIFT;
    case PAD_LB: return OSK_C_CURL;
    case PAD_RB: return OSK_C_CURR;
    case PAD_LT: return OSK_C_PGPREV;
    case PAD_RT: return OSK_C_PGNEXT;
    case PAD_START: return OSK_C_DONE;
    case PAD_BACK: return OSK_C_CANCEL;
    case PAD_LS: return OSK_C_CAPS;
    case PAD_RS: return OSK_C_SHOW;
    }
    return 0;
}
static int repeats(int cmd) { return cmd == OSK_C_UP || cmd == OSK_C_DOWN || cmd == OSK_C_LEFT || cmd == OSK_C_RIGHT ||
                                     cmd == OSK_C_BKSP || cmd == OSK_C_CURL || cmd == OSK_C_CURR; }

static void close_panel(void)
{
    S.open = 0;
    __atomic_store_n(&active, 0, __ATOMIC_RELEASE);
    plane_off();
}

static void service(uint64_t now)
{
    if (!S.open) return;
    // the layout setting (the keyboard typed on last)
    osk_core_layout(&C, osk_text_layout());
    // pads: presses since the last time, then held directions repeat
    uint32_t pr = __atomic_exchange_n(&press_acc, 0, __ATOMIC_ACQ_REL), held = 0;
    int lx = 0, ly = 0;
    for (int s = 0; s < PADS; s++) {
        held |= __atomic_load_n(&pad_held[s], __ATOMIC_ACQUIRE);
        int x = __atomic_load_n(&pad_lx[s], __ATOMIC_RELAXED), y = __atomic_load_n(&pad_ly[s], __ATOMIC_RELAXED);
        if (x * x + y * y > lx * lx + ly * ly) { lx = x; ly = y; }
    }
    // the left stick as a d-pad (on past 20000, off inside 12000)
    int ax = lx < 0 ? -lx : lx, ay = ly < 0 ? -ly : ly, sd = 0;
    if ((ax > ay ? ax : ay) > (S.stick_dir ? 12000 : 20000))
        sd = ax > ay ? (lx < 0 ? PAD_LEFT : PAD_RIGHT) + 1 : (ly < 0 ? PAD_UP : PAD_DOWN) + 1;
    if (sd && sd != S.stick_dir) pr |= BIT(sd - 1);
    S.stick_dir = sd;
    if (sd) held |= BIT(sd - 1);
    for (int b = 0; b < PAD_NBUTTONS && !C.result; b++) {
        if (!(pr & BIT(b))) continue;
        int cmd = pad_cmd(b);
        if (!cmd) continue;
        osk_core_cmd(&C, cmd);
        if (repeats(cmd)) { S.rep_cmd = (uint32_t)b + 1; S.rep_t = now + REP_DELAY; }
    }
    if (S.rep_cmd && !(held & BIT(S.rep_cmd - 1))) S.rep_cmd = 0;
    if (S.rep_cmd && now >= S.rep_t && !C.result) {
        osk_core_cmd(&C, pad_cmd((int)S.rep_cmd - 1));
        S.rep_t = now + REP_RATE;
    }
    // keyboards
    uint32_t t = __atomic_load_n(&kq_tail, __ATOMIC_RELAXED);
    while (t != __atomic_load_n(&kq_head, __ATOMIC_ACQUIRE)) {
        uint16_t e = kq[t % KQ];
        t++;
        __atomic_store_n(&kq_tail, t, __ATOMIC_RELEASE);
        if (C.result) continue;
        int did = osk_core_key(&C, e & 0xFF, e >> 8);
        if (did && !C.result && !(C.flags & PIN_OSK_F_KEEP_ON_KEY)) C.result = PIN_OSK_EV_KEYBOARD;
    }
    // the pointer: hovering a key focuses it
    int x, y;
    if (osk_pointer_at(&x, &y) && (x != S.px || y != S.py)) {
        S.px = x; S.py = y;
        for (int r = 0; r < C.g.nrows; r++)
            for (int i = 0; i < C.g.r[r].n; i++) {
                int kx, ky, kw;
                key_rect(r, i, &kx, &ky, &kw);
                if (x >= S.x + kx && x < S.x + kx + kw && y >= S.y + ky && y < S.y + ky + KH) osk_core_focus(&C, r, i);
            }
    }
    // the hints follow the device used last
    struct pin_input_hint h;
    inputhint_get(&h);
    if (h.generation != S.hint_gen) { S.hint_gen = h.generation; S.hint = h; C.dirty = 1; }
    if (C.result) { close_panel(); return; }
    if (C.dirty || !S.painted) {
        C.dirty = 0;
        paint();
        if (osk_owner_front(S.owner)) plane_on();
    }
}

void osk_ov_prepare(void)
{
    if (!S.open && !S.on_screen && !S.pending) return;     // the usual case
    S.last_build = osk_now_us();
    if (!S.open) plane_off();
    else {
        int front = osk_owner_front(S.owner);
        __atomic_store_n(&active, front, __ATOMIC_RELEASE);
        if (!front) plane_off();
        else if (!S.on_screen && S.painted) plane_on();
    }
    S.pending = 0;
}

void osk_ov_tick(const void *front)
{
    if (!S.open) return;
    uint64_t now = osk_now_us();
    if (front == S.owner) service(now);
    int f = S.open && osk_owner_front(S.owner);
    __atomic_store_n(&active, f, __ATOMIC_RELEASE);
    if (!f && S.on_screen) plane_off();
    if (f && !S.on_screen && S.painted) plane_on();
    // a program that does not present: put the change on screen ourselves
    if (S.pending && now - S.last_build > 25000) hvs_refresh();
}

int osk_ov_mouse_button(int code, int down)
{
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE) || !S.on_screen) return 0;
    int x, y;
    if (!osk_pointer_at(&x, &y)) return 0;
    if (x < S.x || y < S.y || x >= S.x + S.w || y >= S.y + S.h) return 0;
    if (code == 0 && down) {
        for (int r = 0; r < C.g.nrows; r++)
            for (int i = 0; i < C.g.r[r].n; i++) {
                int kx, ky, kw;
                key_rect(r, i, &kx, &ky, &kw);
                if (x >= S.x + kx && x < S.x + kx + kw && y >= S.y + ky && y < S.y + ky + KH) {
                    osk_core_focus(&C, r, i);
                    osk_core_cmd(&C, OSK_C_PRESS);
                }
            }
    }
    if (code == 1 && down) osk_core_cmd(&C, OSK_C_BKSP);   // right click: delete
    return 1;
}

// ---- OSK1 -------------------------------------------------------------------------------
int osk_ov_is_open(void) { return S.owner != 0; }

int osk_ov_open(const void *owner, uint32_t kind, uint32_t flags, uint32_t max_len,
                const char *title, const char *text_, int32_t cursor)
{
    if (!owner || kind >= PIN_OSK_KIND_COUNT || max_len > PIN_OSK_LEN_MAX) return PIN_E_INVAL;
    if (S.owner && S.owner != owner) return PIN_E_BUSY;
    osk_core_open(&C, kind, flags, max_len, title, text_, cursor, osk_text_layout());
    S.owner = owner;
    S.open = 1;
    S.painted = 0;
    S.rep_cmd = 0;
    S.stick_dir = 0;
    S.px = S.py = -1;
    inputhint_get(&S.hint);
    S.hint_gen = S.hint.generation;
    __atomic_store_n(&press_acc, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&kq_tail, __atomic_load_n(&kq_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
    for (int s = 0; s < PADS; s++) __atomic_store_n(&pad_held[s], 0, __ATOMIC_RELEASE);
    __atomic_store_n(&active, 1, __ATOMIC_RELEASE);
    C.dirty = 1;
    service(osk_now_us());
    return 0;
}

static void end_session(void)
{
    close_panel();
    S.owner = 0;
    osk_core_wipe(&C);
}

int osk_ov_poll(const void *owner, struct pin_osk_event *ev)
{
    if (!ev) return PIN_E_INVAL;
    if (!S.owner || S.owner != owner) return 0;
    service(osk_now_us());
    if (!C.result && !C.edited) return 0;
    memset(ev, 0, sizeof *ev);
    ev->size = sizeof *ev;
    ev->type = C.result ? (uint32_t)C.result : PIN_OSK_EV_EDIT;
    memcpy(ev->text, C.text, sizeof ev->text);
    ev->len = (uint32_t)C.len;
    ev->cursor = (uint32_t)C.cur;
    ev->panel_y = S.on_screen ? S.y : 0;
    C.edited = 0;
    if (C.result) end_session();
    return 1;
}

int osk_ov_close(const void *owner)
{
    if (!S.owner || S.owner != owner) return 0;
    end_session();
    return 0;
}

int osk_ov_set_text(const void *owner, const char *t, int32_t cursor)
{
    if (!S.owner || S.owner != owner || !S.open) return PIN_E_INVAL;
    osk_core_set_text(&C, t, cursor);
    return 0;
}

void osk_ov_owner_gone(const void *p)
{
    if (p && S.owner == p) end_session();
}

#ifndef HOST
#include "loader.h"
#include "loader_int.h"
#include "sysui.h"
#include "launch_cover.h"
#include "pointer.h"
#include "inputdev.h"
#include "kernel.h"
int osk_owner_front(const void *owner)
{
    const struct prog *p = owner;
    if (!p || p->state != PROG_RUNNING || loader_front(0) != p->slot) return 0;
    if (p->slot != SLOT_MICRO && p->slot != SLOT_SAVER && sysui_active()) return 0;
    return !launch_cover_showing();
}
int osk_pointer_at(int *x, int *y) { return pointer_visible_at(x, y); }
int osk_text_layout(void) { return inputdev_text_layout(); }
uint64_t osk_now_us(void) { return read_cntpct() * 1000000ULL / read_cntfrq(); }
#endif
