// osk_core.c - the on-screen keyboard's state (osk_core.h): layouts, pages,
// the edit, focus movement. Pure; host-tested by test/osk_host.
// GPL-2.0-or-later.
#include <string.h>
#include "osk_core.h"
#include "inputdev.h"

// ---- UTF-8 ------------------------------------------------------------------
unsigned osk_utf8_dec(const char *s, int *n)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) { *n = 1; return u[0]; }
    if ((u[0] & 0xE0) == 0xC0 && (u[1] & 0xC0) == 0x80) { *n = 2; return (unsigned)(u[0] & 0x1F) << 6 | (u[1] & 0x3F); }
    if ((u[0] & 0xF0) == 0xE0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *n = 3; return (unsigned)(u[0] & 0x0F) << 12 | (unsigned)(u[1] & 0x3F) << 6 | (u[2] & 0x3F);
    }
    if ((u[0] & 0xF8) == 0xF0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *n = 4; return 0xFFFD;                       // outside the BMP: kept as is, drawn as one unknown
    }
    *n = 1;
    return 0xFFFD;
}

int osk_utf8_enc(unsigned cp, char *o)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

int osk_chars(const char *s)
{
    int n = 0, k;
    while (*s) { osk_utf8_dec(s, &k); s += k; n++; }
    return n;
}

// Copy UTF-8 into o (cap bytes), whole characters only, at most maxch of
// them, no control characters but '\n' when nl. Returns bytes.
static int copy_text(char *o, int cap, const char *s, int maxch, int nl)
{
    int n = 0, ch = 0, k;
    while (s && *s && ch < maxch) {
        unsigned cp = osk_utf8_dec(s, &k);
        if (n + k >= cap) break;
        if (cp >= 32 || (nl && cp == '\n')) { memcpy(o + n, s, (size_t)k); n += k; ch++; }
        s += k;
    }
    o[n] = 0;
    return n;
}

// ---- the keys -----------------------------------------------------------------
// Letter pages per layout: 4 rows, unshifted / shifted (UTF-8; one key per
// character). Row 0 has the digits first, as phones and consoles do.
struct lay { const char *lo[4], *hi[4]; };
static const struct lay L_UK = {
    { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'#", "\\zxcvbnm,./" },
    { "!\"£$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:@~", "|ZXCVBNM<>?" } };
static const struct lay L_US = {
    { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'\\", "`zxcvbnm,./" },
    { "!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"|", "~ZXCVBNM<>?" } };
static const struct lay L_DE = {
    { "1234567890ß'", "qwertzuiopü+", "asdfghjklöä#", "<yxcvbnm,.-" },
    { "!\"§$%&/()=?`", "QWERTZUIOPÜ*", "ASDFGHJKLÖÄ'", ">YXCVBNM;:_" } };
static const struct lay L_FR = {
    { "1234567890éè", "azertyuiopçà", "qsdfghjklmù*", "<wxcvbn,;:!" },
    { "&\"'(-_)=+°ÉÈ", "AZERTYUIOPÇÀ", "QSDFGHJKLMÙµ", ">WXCVBN?./§" } };
static const char *const ACCENTS[4] = {
    "àáâäãåæçèéêë", "ìíîïñòóôöõøœ", "ùúûüýÿßðþ¿¡ª", "«»¨´¸°ºµ¶¤¬·" };
static const char *const SYMBOLS[4] = {
    "!\"#$%&'()*+,", "-./:;<=>?@[\\", "]^_`{|}~£€¥¢", "§°±×÷©®¬¦µ¶¿" };
static const char *const DIGITS[4] = { "123", "456", "789", ".0-" };

static const struct lay *lay_of(int layout)
{
    switch (layout) {
    case INPUT_KBD_US: return &L_US;
    case INPUT_KBD_DE: return &L_DE;
    case INPUT_KBD_FR: return &L_FR;
    default: return &L_UK;
    }
}

static unsigned upper(unsigned cp)
{
    if (cp >= 'a' && cp <= 'z') return cp - 32;
    if (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7) return cp - 32;
    if (cp == 0xFF) return 0x178;
    if (cp == 0x153) return 0x152;
    return cp;
}

static void add(struct osk_row *r, int act, int w, unsigned cp, const char *str)
{
    if (r->n >= OSK_RKEYS) return;
    struct osk_key *k = &r->k[r->n++];
    k->act = (uint8_t)act; k->w = (uint8_t)w; k->cp = (uint16_t)cp; k->str = str; k->x = 0;
}

static void chars_row(struct osk_row *r, const char *s, int w, int up)
{
    int n;
    while (*s) { unsigned cp = osk_utf8_dec(s, &n); s += n; add(r, OSK_A_CHAR, w, up ? upper(cp) : cp, 0); }
}

static void place(struct osk_row *r)                   // centre the row in the grid
{
    int t = 0;
    for (int i = 0; i < r->n; i++) t += r->k[i].w;
    int x = (OSK_GRID_W - t) / 2;
    if (x < 0) x = 0;
    for (int i = 0; i < r->n; i++) { r->k[i].x = (uint8_t)x; x += r->k[i].w; }
}

static void build(struct osk_core *c)
{
    struct osk_grid *g = &c->g;
    memset(g, 0, sizeof *g);
    if (c->kind == PIN_OSK_NUMBER) {
        for (int i = 0; i < 4; i++) chars_row(&g->r[i], DIGITS[i], 4, 0);
        struct osk_row *b = &g->r[4];
        add(b, OSK_A_LEFT, 3, 0, 0); add(b, OSK_A_RIGHT, 3, 0, 0); add(b, OSK_A_BKSP, 3, 0, 0); add(b, OSK_A_DONE, 3, 0, 0);
    } else {
        int up = c->shift != 0;
        for (int i = 0; i < 4; i++) {
            if (c->page == OSK_PAGE_LETTERS) chars_row(&g->r[i], (up ? lay_of(c->layout)->hi : lay_of(c->layout)->lo)[i], 2, 0);
            else if (c->page == OSK_PAGE_ACCENTS) chars_row(&g->r[i], ACCENTS[i], 2, up);
            else chars_row(&g->r[i], SYMBOLS[i], 2, 0);
        }
        struct osk_row *b = &g->r[4];
        add(b, OSK_A_SHIFT, 3, 0, 0);
        add(b, OSK_A_PAGE, 3, 0, 0);
        if (c->kind == PIN_OSK_URL || c->kind == PIN_OSK_EMAIL) {
            add(b, OSK_A_CHAR, 2, c->kind == PIN_OSK_URL ? '/' : '@', 0);
            add(b, OSK_A_SPACE, 4, 0, 0);
            add(b, OSK_A_STR, 3, 0, ".com");
            add(b, OSK_A_LEFT, 2, 0, 0); add(b, OSK_A_RIGHT, 2, 0, 0);
            add(b, OSK_A_BKSP, 2, 0, 0);
        } else {
            int extra = (c->flags & PIN_OSK_F_MULTILINE) || c->kind == PIN_OSK_PASSWORD;
            add(b, OSK_A_SPACE, extra ? 6 : 8, 0, 0);
            if (c->kind == PIN_OSK_PASSWORD) add(b, OSK_A_SHOW, 2, 0, 0);
            else if (c->flags & PIN_OSK_F_MULTILINE) add(b, OSK_A_ENTER, 2, 0, 0);
            add(b, OSK_A_LEFT, 2, 0, 0); add(b, OSK_A_RIGHT, 2, 0, 0);
            add(b, OSK_A_BKSP, 3, 0, 0);
        }
        add(b, OSK_A_DONE, 3, 0, 0);
    }
    g->nrows = 5;
    for (int i = 0; i < g->nrows; i++) place(&g->r[i]);
    if (c->row >= g->nrows) c->row = g->nrows - 1;
    if (c->col >= g->r[c->row].n) c->col = g->r[c->row].n - 1;
    if (c->col < 0) c->col = 0;
    c->dirty = 1;
}

void osk_key_label(const struct osk_core *c, const struct osk_key *k, char *o, int cap)
{
    const char *s = "";
    char b[8];
    switch (k->act) {
    case OSK_A_CHAR: b[osk_utf8_enc(k->cp, b)] = 0; s = b; break;
    case OSK_A_STR: s = k->str; break;
    case OSK_A_SHIFT: s = c->shift == 2 ? "Caps" : "Shift"; break;
    case OSK_A_PAGE: s = c->page == OSK_PAGE_LETTERS ? "\xC3\xA0\xC3\xA9" /* àé */ : c->page == OSK_PAGE_ACCENTS ? "#+=" : "abc"; break;
    case OSK_A_SPACE: s = "Space"; break;
    case OSK_A_BKSP: s = "Delete"; break;
    case OSK_A_DONE: s = c->kind == PIN_OSK_SEARCH ? "Search" : "Done"; break;
    case OSK_A_ENTER: s = "Enter"; break;
    case OSK_A_SHOW: s = c->show ? "Hide" : "Show"; break;
    default: break;                                   // LEFT / RIGHT: drawn as arrows
    }
    int n = (int)strlen(s);
    if (n >= cap) n = cap - 1;
    memcpy(o, s, (size_t)n);
    o[n] = 0;
}

// ---- the edit -------------------------------------------------------------------
static int nl_ok(const struct osk_core *c) { return (c->flags & PIN_OSK_F_MULTILINE) != 0; }

static void changed(struct osk_core *c) { c->edited = 1; c->dirty = 1; }

int osk_core_type(struct osk_core *c, unsigned cp)
{
    if (c->result) return 0;
    if (cp == '\n' ? !nl_ok(c) : cp < 32 || cp == 0x7F) return 0;
    if (c->kind == PIN_OSK_NUMBER && !((cp >= '0' && cp <= '9') || cp == '.' || cp == '-' || cp == ',')) return 0;
    if (cp > 0xFFFF) return 0;
    char b[4];
    int k = osk_utf8_enc(cp, b);
    if (osk_chars(c->text) >= c->maxch || c->len + k >= PIN_OSK_TEXT_MAX) return 0;
    memmove(c->text + c->cur + k, c->text + c->cur, (size_t)(c->len - c->cur + 1));
    memcpy(c->text + c->cur, b, (size_t)k);
    c->len += k; c->cur += k;
    if (c->shift == 1) { c->shift = 0; build(c); }
    changed(c);
    return 1;
}

static void type_str(struct osk_core *c, const char *s)
{
    int n;
    while (*s) { unsigned cp = osk_utf8_dec(s, &n); s += n; if (!osk_core_type(c, cp)) break; }
}

static int prev_len(const struct osk_core *c, int at)   // bytes of the character before at
{
    int i = at;
    while (i > 0) { i--; if (((unsigned char)c->text[i] & 0xC0) != 0x80) break; }
    return at - i;
}

static void bksp(struct osk_core *c)
{
    if (!c->cur) return;
    int k = prev_len(c, c->cur);
    memmove(c->text + c->cur - k, c->text + c->cur, (size_t)(c->len - c->cur + 1));
    c->cur -= k; c->len -= k;
    changed(c);
}

static void del_fwd(struct osk_core *c)
{
    if (c->cur >= c->len) return;
    int k;
    osk_utf8_dec(c->text + c->cur, &k);
    memmove(c->text + c->cur, c->text + c->cur + k, (size_t)(c->len - c->cur - k + 1));
    c->len -= k;
    changed(c);
}

static void cur_move(struct osk_core *c, int d)
{
    if (d < 0 && c->cur > 0) { c->cur -= prev_len(c, c->cur); changed(c); }
    if (d > 0 && c->cur < c->len) { int k; osk_utf8_dec(c->text + c->cur, &k); c->cur += k; changed(c); }
}

static void finish(struct osk_core *c, int how)
{
    if (c->result) return;
    if (how == PIN_OSK_EV_CANCEL) {
        memcpy(c->text, c->init, sizeof c->text);
        c->len = (int)strlen(c->text); c->cur = c->len;
    }
    c->result = how;
    c->dirty = 1;
}

void osk_core_open(struct osk_core *c, uint32_t kind, uint32_t flags, uint32_t max_len,
                   const char *title, const char *text, int32_t cursor, int layout)
{
    memset(c, 0, sizeof *c);
    c->kind = kind < PIN_OSK_KIND_COUNT ? kind : PIN_OSK_TEXT;
    c->flags = flags & (PIN_OSK_F_MULTILINE | PIN_OSK_F_PREVIEW | PIN_OSK_F_KEEP_ON_KEY);
    c->maxch = max_len ? (int)(max_len > PIN_OSK_LEN_MAX ? PIN_OSK_LEN_MAX : max_len) : 255;
    c->layout = layout;
    copy_text(c->title, sizeof c->title, title, PIN_OSK_TITLE_MAX, 0);
    c->len = copy_text(c->text, sizeof c->text, text, c->maxch, nl_ok(c));
    memcpy(c->init, c->text, sizeof c->init);
    c->cur = cursor < 0 || cursor > c->len ? c->len : cursor;
    while (c->cur > 0 && ((unsigned char)c->text[c->cur] & 0xC0) == 0x80) c->cur--;   // on a character boundary
    c->row = 1; c->col = 0;
    if (c->kind == PIN_OSK_NUMBER) c->row = 0;
    build(c);
}

void osk_core_set_text(struct osk_core *c, const char *t, int32_t cursor)
{
    c->len = copy_text(c->text, sizeof c->text, t, c->maxch, nl_ok(c));
    c->cur = cursor < 0 || cursor > c->len ? c->len : cursor;
    while (c->cur > 0 && ((unsigned char)c->text[c->cur] & 0xC0) == 0x80) c->cur--;
    c->dirty = 1;                                      // the program knows: no edit event
}

void osk_core_layout(struct osk_core *c, int layout)
{
    if (layout == c->layout) return;
    c->layout = layout;
    build(c);
}

void osk_core_focus(struct osk_core *c, int row, int col)
{
    if (row < 0 || row >= c->g.nrows || col < 0 || col >= c->g.r[row].n) return;
    if (row != c->row || col != c->col) { c->row = row; c->col = col; c->dirty = 1; }
}

static void set_page(struct osk_core *c, int d)
{
    if (c->kind == PIN_OSK_NUMBER) return;
    c->page = (c->page + d + OSK_PAGES) % OSK_PAGES;
    build(c);
}

// Up / down: the key under the centre of the focused one.
static void vert(struct osk_core *c, int d)
{
    int r = c->row + d;
    if (r < 0 || r >= c->g.nrows) return;
    const struct osk_key *k = &c->g.r[c->row].k[c->col];
    int mid = 2 * k->x + k->w, best = 0, bd = 1 << 30;
    for (int i = 0; i < c->g.r[r].n; i++) {
        const struct osk_key *q = &c->g.r[r].k[i];
        int dd = mid < 2 * q->x ? 2 * q->x - mid : mid >= 2 * (q->x + q->w) ? mid - 2 * (q->x + q->w) + 1 : 0;
        if (dd < bd) { bd = dd; best = i; }
    }
    c->row = r; c->col = best; c->dirty = 1;
}

static void press(struct osk_core *c)
{
    const struct osk_key *k = &c->g.r[c->row].k[c->col];
    switch (k->act) {
    case OSK_A_CHAR: osk_core_type(c, k->cp); break;
    case OSK_A_STR: type_str(c, k->str); break;
    case OSK_A_SHIFT: osk_core_cmd(c, OSK_C_SHIFT); break;
    case OSK_A_PAGE: set_page(c, 1); break;
    case OSK_A_SPACE: osk_core_type(c, ' '); break;
    case OSK_A_BKSP: bksp(c); break;
    case OSK_A_LEFT: cur_move(c, -1); break;
    case OSK_A_RIGHT: cur_move(c, 1); break;
    case OSK_A_DONE: finish(c, PIN_OSK_EV_DONE); break;
    case OSK_A_ENTER: osk_core_type(c, '\n'); break;
    case OSK_A_SHOW: c->show = !c->show; c->dirty = 1; break;
    }
}

void osk_core_cmd(struct osk_core *c, int cmd)
{
    if (c->result) return;
    int n = c->g.r[c->row].n;
    switch (cmd) {
    case OSK_C_UP: vert(c, -1); break;
    case OSK_C_DOWN: vert(c, 1); break;
    case OSK_C_LEFT: c->col = c->col > 0 ? c->col - 1 : n - 1; c->dirty = 1; break;
    case OSK_C_RIGHT: c->col = c->col < n - 1 ? c->col + 1 : 0; c->dirty = 1; break;
    case OSK_C_PRESS: press(c); break;
    case OSK_C_BKSP: bksp(c); break;
    case OSK_C_SPACE: osk_core_type(c, ' '); break;
    case OSK_C_SHIFT:
        if (c->kind == PIN_OSK_NUMBER) break;
        c->shift = (c->shift + 1) % 3; build(c); break;
    case OSK_C_CAPS:
        if (c->kind == PIN_OSK_NUMBER) break;
        c->shift = c->shift == 2 ? 0 : 2; build(c); break;
    case OSK_C_CURL: cur_move(c, -1); break;
    case OSK_C_CURR: cur_move(c, 1); break;
    case OSK_C_PGPREV: set_page(c, -1); break;
    case OSK_C_PGNEXT: set_page(c, 1); break;
    case OSK_C_DONE: finish(c, PIN_OSK_EV_DONE); break;
    case OSK_C_CANCEL: finish(c, PIN_OSK_EV_CANCEL); break;
    case OSK_C_SHOW: if (c->kind == PIN_OSK_PASSWORD) { c->show = !c->show; c->dirty = 1; } break;
    }
}

int osk_core_key(struct osk_core *c, unsigned u, unsigned mods)
{
    if (c->result) return 0;
    int ctrl = (mods & 0x11) != 0;
    switch (u) {
    case 0x28: case 0x58:                              // Enter: Done (a new line when multi-line, Ctrl+Enter done)
        if (nl_ok(c) && !ctrl) return osk_core_type(c, '\n');
        finish(c, PIN_OSK_EV_DONE); return 1;
    case 0x29: finish(c, PIN_OSK_EV_CANCEL); return 1; // Esc
    case 0x2A: bksp(c); return 1;                      // Backspace
    case 0x4C: del_fwd(c); return 1;                   // Delete
    case 0x50: cur_move(c, -1); return 1;              // Left / Right
    case 0x4F: cur_move(c, 1); return 1;
    case 0x4D: if (c->cur != c->len) { c->cur = c->len; changed(c); } return 1;   // End
    case 0x2B: return 0;                               // Tab: nothing
    }
    if (ctrl) return 0;
    int cp = keylayout_cp(c->layout, u, mods);
    if (cp <= 0 || cp == '\r' || cp == '\b' || cp == '\t' || cp == 0x1B) return 0;
    return osk_core_type(c, (unsigned)cp);
}

void osk_core_wipe(struct osk_core *c)
{
    volatile char *p = (volatile char *)c;
    for (size_t i = 0; i < sizeof *c; i++) p[i] = 0;
}
