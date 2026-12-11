// sysui_osk.c - the mini-dash's text entry page: a field (masked for
// passwords, with show/hide) and an on-screen keyboard for the pad, plus
// typing on the physical keyboard (US layout). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "sysui_int.h"

// 4 rows x 12 keys, US layout; shift gives the upper set. Every printable
// ASCII character is on one of the two layers.
static const char *const lo[4] = { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'\\", "zxcvbnm,./`" };
static const char *const hi[4] = { "!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"|", "ZXCVBNM<>?~" };
#define COLS 12
// Bottom row: wide keys.
enum { B_SHIFT, B_SPACE, B_DEL, B_SHOW, B_DONE, NB };
static const char *const bname[NB] = { "Shift", "Space", "Delete", "Show", "Done" };
static const int bspan[NB] = { 2, 4, 2, 2, 2 };      // in key widths, total 12

static char buf[128], prompt_[96], title_[64];
static int len, maxlen_, secret_, shown, shift;
static int row, col;                                 // focus: row 0..4 (4 = bottom), col
static void (*done_)(const char *);
static void (*native_done_)(const char *, int);
static int active_, native_, grid_;

void su_text_open(const char *title, const char *prompt, int secret, int maxlen,
                  void (*done)(const char *text))
{
    su_text_abort();
    active_ = 1; native_ = 0; grid_ = 1;
    strncpy(title_, title, sizeof title_ - 1); title_[sizeof title_ - 1] = 0;
    strncpy(prompt_, prompt, sizeof prompt_ - 1); prompt_[sizeof prompt_ - 1] = 0;
    secret_ = secret; shown = 0; shift = 0;
    maxlen_ = maxlen < (int)sizeof buf - 1 ? maxlen : (int)sizeof buf - 1;
    memset(buf, 0, sizeof buf); len = 0;
    row = 1; col = 0;
    done_ = done;
    su_push(&su_page_text);
}

static void wipe(void) { volatile char *p = buf; for (size_t i = 0; i < sizeof buf; i++) p[i] = 0; len = 0; }

void su_text_abort(void)
{
    void (*d)(const char *, int) = active_ ? native_done_ : 0;
    active_ = 0; done_ = 0; native_done_ = 0;
    wipe();
    if (d) d("", 2);
}

void su_text_open_native(const char *title, const char *prompt, const char *initial,
                         int secret, int maxlen, int grid,
                         void (*done)(const char *, int))
{
    su_text_open(title, prompt, secret, maxlen, 0);
    native_ = 1; grid_ = grid; native_done_ = done;
    if (!grid_) row = 0;
    while (initial[len] && len < maxlen_) { buf[len] = initial[len]; len++; }
    buf[len] = 0;
}

static void add(int c) { if (len < maxlen_) { buf[len++] = (char)c; buf[len] = 0; } }

static void confirm(void)
{
    char out[sizeof buf];
    memcpy(out, buf, sizeof out);
    void (*d)(const char *) = done_;
    void (*nd)(const char *, int) = native_done_;
    active_ = 0; done_ = 0; native_done_ = 0;
    wipe();
    su_pop();                               // before done(): it may open another page
    if (d) d(out);
    if (nd) nd(out, 1);
    volatile char *p = out; for (size_t i = 0; i < sizeof out; i++) p[i] = 0;
}

static int bottom_at(int c)                 // key-column -> bottom key index
{
    int x = 0;
    for (int i = 0; i < NB; i++) { x += bspan[i]; if (c < x) return i; }
    return NB - 1;
}
static int bottom_col(int b) { int x = 0; for (int i = 0; i < b; i++) x += bspan[i]; return x; }

static int row_len(int r) { return r == 4 ? COLS : (int)strlen(lo[r]); }

static void press_key(void)
{
    if (row < 4) {
        const char *k = (shift ? hi : lo)[row];
        if (col < (int)strlen(k)) add(k[col]);
        if (shift == 1) shift = 0;          // one-shot (2 = locked; not offered yet)
        return;
    }
    switch (bottom_at(col)) {
    case B_SHIFT: shift = !shift; break;
    case B_SPACE: add(' '); break;
    case B_DEL: if (len) buf[--len] = 0; break;
    case B_SHOW: shown = !shown; break;
    case B_DONE: confirm(); break;
    }
}

static void text_input(unsigned nav, int ch)
{
    su_dirty();
    if (ch == SU_CH_BS) { if (len) buf[--len] = 0; return; }
    if (ch == SU_CH_ENTER) { confirm(); return; }
    if (ch) { add(ch); return; }
    if (nav & SU_BACK) { su_text_abort(); su_pop(); return; }
    if (!grid_) {
        if (nav & (SU_UP|SU_DOWN)) row = !row;
        if ((nav & SU_TAB_NEXT) || ((nav & SU_OK) && row)) { grid_ = 1; row = 1; col = 0; return; }
        if (nav & SU_OK) confirm();
        return;
    }
    if (nav & SU_ALT) { shift = !shift; return; }   // Tab / pad Back: shift
    if (nav & SU_UP && row > 0) { if (row == 4) col = bottom_col(bottom_at(col)); row--; }
    if (nav & SU_DOWN && row < 4) row++;
    if (nav & SU_LEFT) {
        if (row == 4) { int b = bottom_at(col); col = bottom_col(b > 0 ? b - 1 : NB - 1); }
        else col = col > 0 ? col - 1 : row_len(row) - 1;
    }
    if (nav & SU_RIGHT) {
        if (row == 4) { int b = bottom_at(col); col = bottom_col(b < NB - 1 ? b + 1 : 0); }
        else col = col < row_len(row) - 1 ? col + 1 : 0;
    }
    if (row < 4 && col >= row_len(row)) col = row_len(row) - 1;
    if (nav & SU_OK) press_key();
}

#define KW 42
#define KH 56
#define KG 4

static void key(struct surf *s, int x, int y, int w, const char *label, int focused, int lit)
{
    uint32_t bg = lit ? SU_RASP_CORE : focused ? SU_SLATE : SU_GRAPHITE;
    if (focused) su_focus_ring(s, x, y, w, KH, 10, SU_CARBON);
    su_rrect(s, x, y, w, KH, 10, bg);
    const struct sfont *f = label[0] && label[1] ? &sysui_f_small : &sysui_f_body;
    int tw = su_text_w(f, label);
    su_text(s, f, x + (w - tw) / 2, y + (KH - f->line) / 2, label, lit ? SU_ON_ACCENT : SU_WHITE, 0);
}

static void text_draw(struct surf *s, long t)
{
    su_header(s, native_ ? "TEXT ENTRY" : "WI-FI", title_);
    int y = SU_TOP;
    su_text(s, &sysui_f_small, SU_MX, y, prompt_, SU_MIST, SU_PW - SU_MX);
    y += 36;

    // the field
    int fx = SU_MX, fw = SU_PW - 2 * SU_MX, fh = 64;
    su_rrect(s, fx, y, fw, fh, 12, SU_RASP_LIGHT);
    su_rrect(s, fx + 2, y + 2, fw - 4, fh - 4, 10, SU_VOID);
    char vis[sizeof buf];
    int n = 0;
    for (int i = 0; i < len; i++) vis[n++] = secret_ && !shown ? (char)0xB7 : buf[i];
    vis[n] = 0;
    // keep the end visible: drop leading characters until it fits
    const char *v = vis;
    while (*v && su_text_w(&sysui_f_body, v) > fw - 48) v++;
    int ex = su_text(s, &sysui_f_body, fx + 20, y + (fh - sysui_f_body.line) / 2, v, SU_WHITE, 0);
    if ((t / 500) & 1) su_fill(s, ex + 2, y + 16, 2, fh - 32, SU_RASP_LIGHT);   // caret
    y += fh + 12;
    char cnt[24];
    int k = 0;
    int a = len, b = maxlen_;
    char tmp[8]; int m = 0;
    do { tmp[m++] = (char)('0' + a % 10); a /= 10; } while (a);
    while (m) cnt[k++] = tmp[--m];
    cnt[k++] = ' '; cnt[k++] = '/'; cnt[k++] = ' ';
    do { tmp[m++] = (char)('0' + b % 10); b /= 10; } while (b);
    while (m) cnt[k++] = tmp[--m];
    cnt[k] = 0;
    su_text(s, &sysui_f_small, fx + fw - su_text_w(&sysui_f_small, cnt), y, cnt, SU_MIST, 0);
    y += 44;

    if (!grid_) {
        su_row(s, y, "Done", 0, row == 0, 0);
        su_row(s, y + SU_ROW_H + SU_ROW_GAP, "On-screen keyboard", 0, row == 1, 0);
        su_hints(s, "[A|Enter] Done [B|Esc] Cancel [RB|] Keyboard");
        volatile char *z = vis; for (size_t i=0;i<sizeof vis;i++) z[i]=0;
        return;
    }
    volatile char *z = vis; for (size_t i=0;i<sizeof vis;i++) z[i]=0;

    // the keyboard
    int kx0 = (SU_PW - (COLS * KW + (COLS - 1) * KG)) / 2;
    for (int r = 0; r < 4; r++) {
        const char *keys = (shift ? hi : lo)[r];
        int nk = (int)strlen(keys);
        int x = kx0 + (r == 3 ? (KW + KG) / 2 : 0);
        for (int c = 0; c < nk; c++) {
            char l[2] = { keys[c], 0 };
            key(s, x + c * (KW + KG), y, KW, l, row == r && col == c, 0);
        }
        y += KH + KG;
    }
    int x = kx0;
    for (int bk = 0; bk < NB; bk++) {
        int w = bspan[bk] * KW + (bspan[bk] - 1) * KG;
        const char *l = bk == B_SHOW ? (shown ? "Hide" : "Show") : bname[bk];
        if (bk == B_SHOW && !secret_) l = "";
        key(s, x, y, w, l, row == 4 && bottom_at(col) == bk, (bk == B_SHIFT && shift) || bk == B_DONE);
        x += w + KG;
    }
    su_hints(s, "[A|] Type [B|Esc] Cancel [VIEW|Tab] Shift [|Enter] Done");
}

static int text_anim(void) { return 1; }    // caret blink

const struct su_page su_page_text = { "Text", 0, text_input, text_draw, 0, text_anim, 1 };
