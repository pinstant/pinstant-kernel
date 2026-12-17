// test_osk.c - host test of the OS on-screen keyboard: production osk_core.c,
// osk_ov.c, keylayout.c, pin_hints.c and inputhint.c against a fake HVS, a
// fake clock and a fake "program in front". With a directory argument it
// writes the panel over a picture for each look (PPM): UK and German letter
// pages, the symbols and accents pages, a password. GPL-2.0-or-later.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osk_core.h"
#include "osk_ov.h"
#include "gamepad.h"
#include "inputdev.h"
#include "inputhint.h"
#include "pin_abi.h"
#include "sysui_draw.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- fakes -------------------------------------------------------------------
static const uint32_t *ov_buf; static unsigned ov_w, ov_h; static int ov_x, ov_y, ov_argb, refreshes;
void hvs_set_overlay(int i, const void *buf, unsigned w, unsigned h, unsigned pitch, int x, int y)
{ (void)pitch; if (i != OSK_OV_SLOT) return; ov_buf = buf; ov_w = w; ov_h = h; ov_x = x; ov_y = y; }
void hvs_set_overlay_argb(int i, int on) { if (i == OSK_OV_SLOT) ov_argb = on; }
void hvs_screen_size(unsigned *w, unsigned *h) { *w = 1920; *h = 1080; }
void hvs_refresh(void) { refreshes++; osk_ov_prepare(); }
void dcache_clean_range(const void *p, unsigned long n) { (void)p; (void)n; }
struct guest_theme;
void guest_theme_derive(uint32_t mode, uint32_t accent, struct guest_theme *t) { (void)mode; (void)accent; (void)t; abort(); }
static int front = 1, layout = INPUT_KBD_UK, ptr_on, ptr_x, ptr_y;
static uint64_t now = 1000000;
int osk_owner_front(const void *o) { (void)o; return front; }
int osk_pointer_at(int *x, int *y) { if (!ptr_on) return 0; *x = ptr_x; *y = ptr_y; return 1; }
int osk_text_layout(void) { return layout; }
uint64_t osk_now_us(void) { return now; }

static const int OWNER = 1;                // any address will do
#define ME ((const void *)&OWNER)
#define B(x) (1u << (x))

static void pad(uint32_t buttons)          // one pad report, then a pause point
{
    int16_t ax[PAD_NAXES] = { 0 };
    osk_ov_pad(0, buttons, ax, PAD_NAXES);
    osk_ov_tick(ME);
    now += 20000;
}
static void tap(int b) { pad(B(b)); pad(0); }

static struct pin_osk_event ev;
static int poll_(void) { memset(&ev, 0, sizeof ev); ev.size = sizeof ev; return osk_ov_poll(ME, &ev); }

static int open_(uint32_t kind, uint32_t flags, uint32_t max, const char *title, const char *text)
{
    return osk_ov_open(ME, kind, flags, max, title, text, -1);
}

// ---- the core ------------------------------------------------------------------
static void core(void)
{
    struct osk_core c;
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, "T", "ab", -1, INPUT_KBD_UK);
    CHECK(c.len == 2 && c.cur == 2 && c.row == 1 && c.col == 0);
    osk_core_cmd(&c, OSK_C_PRESS);                       // q
    CHECK(!strcmp(c.text, "abq"));
    osk_core_cmd(&c, OSK_C_CURL); osk_core_cmd(&c, OSK_C_CURL);
    CHECK(osk_core_type(&c, 0xE9));                      // é in the middle
    CHECK(!strcmp(c.text, "a\xC3\xA9" "bq") && c.cur == 3);
    osk_core_cmd(&c, OSK_C_BKSP);                        // takes the whole é
    CHECK(!strcmp(c.text, "abq") && c.cur == 1);
    // shift: one key, then back; X twice = caps
    osk_core_cmd(&c, OSK_C_SHIFT);
    osk_core_cmd(&c, OSK_C_PRESS);
    CHECK(!strcmp(c.text, "aQbq") && c.shift == 0);
    osk_core_cmd(&c, OSK_C_SHIFT); osk_core_cmd(&c, OSK_C_SHIFT);
    CHECK(c.shift == 2);
    osk_core_cmd(&c, OSK_C_PRESS); osk_core_cmd(&c, OSK_C_PRESS);
    CHECK(!strncmp(c.text, "aQQQ", 4) && c.shift == 2);
    // UK digits row shifted: £ on 3
    c.row = 0; c.col = 2;
    osk_core_cmd(&c, OSK_C_PRESS);
    CHECK(strstr(c.text, "\xC2\xA3") != 0);
    // up / down keep the column; the bottom row
    c.shift = 0; c.row = 3; c.col = 5;
    osk_core_cmd(&c, OSK_C_DOWN);
    CHECK(c.row == 4 && c.g.r[4].k[c.col].act == OSK_A_SPACE);
    osk_core_cmd(&c, OSK_C_UP);
    CHECK(c.row == 3);
    // pages: accents, symbols, letters
    osk_core_cmd(&c, OSK_C_PGNEXT);
    CHECK(c.page == OSK_PAGE_ACCENTS && c.g.r[0].k[0].cp == 0xE0);
    osk_core_cmd(&c, OSK_C_PGNEXT);
    CHECK(c.page == OSK_PAGE_SYMBOLS && c.g.r[2].k[9].cp == 0x20AC);
    osk_core_cmd(&c, OSK_C_PGPREV); osk_core_cmd(&c, OSK_C_PGPREV);
    CHECK(c.page == OSK_PAGE_LETTERS);
    // Cancel gives the opening text back
    osk_core_cmd(&c, OSK_C_CANCEL);
    CHECK(c.result == PIN_OSK_EV_CANCEL && !strcmp(c.text, "ab"));

    // layouts: German has z where UK has y, and ü ö ä ß
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, 0, 0, -1, INPUT_KBD_DE);
    CHECK(c.g.r[1].k[5].cp == 'z' && c.g.r[1].k[10].cp == 0xFC && c.g.r[0].k[10].cp == 0xDF);
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, 0, 0, -1, INPUT_KBD_FR);
    CHECK(c.g.r[1].k[0].cp == 'a' && c.g.r[2].k[0].cp == 'q' && c.g.r[0].k[10].cp == 0xE9);
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, 0, 0, -1, INPUT_KBD_US);
    CHECK(c.g.r[0].k[2].cp == '3');
    osk_core_cmd(&c, OSK_C_SHIFT);
    CHECK(c.g.r[0].k[2].cp == '#');

    // physical keys follow the layout: £ (UK Shift+3), ß (DE), é (FR), € (DE AltGr+E)
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, 0, 0, -1, INPUT_KBD_UK);
    CHECK(osk_core_key(&c, 0x20, 0x02) && !strcmp(c.text, "\xC2\xA3"));
    c.layout = INPUT_KBD_DE;
    CHECK(osk_core_key(&c, 0x2D, 0) && osk_core_key(&c, 0x08, 0x40));
    c.layout = INPUT_KBD_FR;
    CHECK(osk_core_key(&c, 0x1F, 0));
    CHECK(!strcmp(c.text, "\xC2\xA3\xC3\x9F\xE2\x82\xAC\xC3\xA9"));
    CHECK(osk_core_key(&c, 0x50, 0) && osk_core_key(&c, 0x2A, 0));   // Left, Backspace: the € goes
    CHECK(!strcmp(c.text, "\xC2\xA3\xC3\x9F\xC3\xA9"));
    CHECK(osk_core_key(&c, 0x28, 0) && c.result == PIN_OSK_EV_DONE);  // Enter

    // limits: characters, not bytes; a number pad types digits only
    osk_core_open(&c, PIN_OSK_TEXT, 0, 3, 0, "\xC3\xA9\xC3\xA9", -1, INPUT_KBD_UK);
    CHECK(osk_core_type(&c, 'x') && !osk_core_type(&c, 'y') && osk_chars(c.text) == 3);
    osk_core_open(&c, PIN_OSK_NUMBER, 0, 0, 0, 0, -1, INPUT_KBD_UK);
    CHECK(!osk_core_type(&c, 'a') && osk_core_type(&c, '7') && c.g.r[0].n == 3);
    // single line: no new lines; multi-line: Enter types one
    osk_core_open(&c, PIN_OSK_TEXT, 0, 0, 0, "a\nb", -1, INPUT_KBD_UK);
    CHECK(!strcmp(c.text, "ab") && !osk_core_type(&c, '\n'));
    osk_core_open(&c, PIN_OSK_TEXT, PIN_OSK_F_MULTILINE, 0, 0, "a\nb", -1, INPUT_KBD_UK);
    CHECK(!strcmp(c.text, "a\nb") && osk_core_key(&c, 0x28, 0) && !strcmp(c.text, "a\nb\n") && !c.result);
    // every key row fits the grid, rows are centred
    for (int k = 0; k < PIN_OSK_KIND_COUNT; k++)
        for (int pg = 0; pg < OSK_PAGES; pg++) {
            osk_core_open(&c, (uint32_t)k, k == 0 ? PIN_OSK_F_MULTILINE : 0, 0, 0, 0, -1, INPUT_KBD_FR);
            for (int i = 0; i < pg; i++) osk_core_cmd(&c, OSK_C_PGNEXT);
            for (int r = 0; r < c.g.nrows; r++) {
                const struct osk_row *row = &c.g.r[r];
                CHECK(row->n > 0);
                CHECK(row->k[row->n - 1].x + row->k[row->n - 1].w <= OSK_GRID_W);
            }
        }
}

// ---- the service: pads, keyboards, pointer, events -----------------------------------
static void service(void)
{
    int16_t a0[PAD_NAXES] = { 0 };
    CHECK(osk_ov_pad(0, B(PAD_A), a0, PAD_NAXES) == B(PAD_A));   // A goes down: the app opens its field
    CHECK(open_(PIN_OSK_SEARCH, 0, 40, "Search games", "") == 0);
    CHECK(ov_buf && ov_argb && ov_y + (int)ov_h <= 1080 && ov_x > 0);
    CHECK(osk_ov_open((const void *)&fails, 0, 0, 0, 0, 0, -1) == PIN_E_BUSY);   // someone else's
    CHECK(poll_() == 0);
    // A held when it opened (the press that opened the field): not a key
    int16_t ax[PAD_NAXES] = { 0 };
    ax[PAD_AX_LX] = 5000;
    CHECK(osk_ov_pad(0, B(PAD_A), ax, PAD_NAXES) == 0 && ax[PAD_AX_LX] == 0);   // the app sees nothing
    osk_ov_tick(ME);
    pad(0);
    CHECK(poll_() == 0);
    tap(PAD_A);                                          // q
    tap(PAD_RIGHT); tap(PAD_A);                          // w
    tap(PAD_Y);                                          // space
    tap(PAD_X); tap(PAD_A);                              // W
    CHECK(poll_() == 1 && ev.type == PIN_OSK_EV_EDIT && !strcmp(ev.text, "qw W") && ev.cursor == 4 && ev.panel_y == ov_y);
    CHECK(poll_() == 0);                                 // nothing new
    tap(PAD_B);                                          // delete
    tap(PAD_LB);                                         // cursor left
    CHECK(poll_() == 1 && !strcmp(ev.text, "qw ") && ev.cursor == 2);
    // held direction repeats
    pad(B(PAD_RIGHT));
    for (int i = 0; i < 30; i++) pad(B(PAD_RIGHT));      // 600 ms held
    pad(0);
    // the stick moves too
    memset(ax, 0, sizeof ax); ax[PAD_AX_LY] = 30000;
    osk_ov_pad(0, 0, ax, PAD_NAXES); osk_ov_tick(ME); now += 20000;
    memset(ax, 0, sizeof ax);
    osk_ov_pad(0, 0, ax, PAD_NAXES); osk_ov_tick(ME); now += 20000;
    // Guide is never taken
    CHECK(osk_ov_pad(0, B(PAD_GUIDE), ax, PAD_NAXES) == B(PAD_GUIDE));
    pad(0);
    // Start: Search (done); Start stays away from the app until released
    pad(B(PAD_START));
    CHECK(poll_() == 1 && ev.type == PIN_OSK_EV_DONE && !strcmp(ev.text, "qw "));
    CHECK(!ov_buf);
    CHECK(poll_() == 0 && !osk_ov_is_open());
    CHECK(osk_ov_pad(0, B(PAD_START) | B(PAD_A), ax, PAD_NAXES) == B(PAD_A));   // A is new: the app's
    CHECK(osk_ov_pad(0, 0, ax, PAD_NAXES) == 0);
    CHECK(osk_ov_pad(0, B(PAD_START), ax, PAD_NAXES) == B(PAD_START));

    // View cancels: the opening text comes back
    CHECK(open_(PIN_OSK_TEXT, 0, 0, "Name", "Guest") == 0);
    tap(PAD_A); tap(PAD_BACK);
    CHECK(poll_() == 1 && ev.type == PIN_OSK_EV_CANCEL && !strcmp(ev.text, "Guest"));

    // a physical keyboard: its first key types and closes (KEYBOARD) and stays out of the report
    layout = INPUT_KBD_DE;
    CHECK(open_(PIN_OSK_TEXT, 0, 0, "Name", "Stra") == 0);
    unsigned char r[8] = { 0, 0, 0x2D, 0, 0, 0, 0, 0 };   // ß on a German keyboard
    osk_ov_kbd(r);
    CHECK(r[2] == 0);
    osk_ov_tick(ME);
    CHECK(poll_() == 1 && ev.type == PIN_OSK_EV_KEYBOARD && !strcmp(ev.text, "Stra\xC3\x9F"));
    unsigned char r2[8] = { 0, 0, 0x2D, 0x04, 0, 0, 0, 0 };   // ß still held, a new key: the app's
    osk_ov_kbd(r2);
    CHECK(r2[2] == 0x04 && r2[3] == 0);
    unsigned char r3[8] = { 0 };
    osk_ov_kbd(r3);
    unsigned char r4[8] = { 0, 0, 0x2D, 0, 0, 0, 0, 0 };
    osk_ov_kbd(r4);
    CHECK(r4[2] == 0x2D);                                // released and pressed again: the app's
    osk_ov_kbd(r3);
    // KEEP_ON_KEY: typing goes on in the panel; Home is never taken
    layout = INPUT_KBD_UK;
    CHECK(open_(PIN_OSK_TEXT, PIN_OSK_F_KEEP_ON_KEY, 0, 0, "") == 0);
    unsigned char k1[8] = { 0x02, 0, 0x20, 0, 0, 0, 0, 0 }, k0[8] = { 0 }, kh[8] = { 0, 0, 0x4A, 0, 0, 0, 0, 0 };
    osk_ov_kbd(k1); osk_ov_kbd(k0);
    osk_ov_kbd(kh);
    CHECK(kh[2] == 0x4A);
    osk_ov_kbd(k0);
    osk_ov_tick(ME);
    CHECK(poll_() == 1 && ev.type == PIN_OSK_EV_EDIT && !strcmp(ev.text, "\xC2\xA3"));
    osk_ov_close(ME);
    CHECK(!osk_ov_is_open() && !ov_buf);

    // the pointer clicks keys; hidden behind the mini-dash it takes nothing
    CHECK(open_(PIN_OSK_TEXT, PIN_OSK_F_PREVIEW, 0, "Message", "") == 0);
    ptr_on = 1; ptr_x = ov_x + 36 + 10; ptr_y = ov_y + 20 + 40 + 76 + 72 + 10;   // row 1, the first key
    osk_ov_tick(ME);
    CHECK(osk_ov_mouse_button(0, 1) == 1);
    CHECK(osk_ov_mouse_button(0, 0) == 1);
    ptr_y = 10;
    CHECK(osk_ov_mouse_button(0, 1) == 0);              // off the panel: the app's
    ptr_on = 0;
    CHECK(poll_() == 1 && !strcmp(ev.text, "q"));
    front = 0;
    osk_ov_prepare();
    CHECK(!ov_buf);
    int16_t z[PAD_NAXES] = { 0 };
    CHECK(osk_ov_pad(1, B(PAD_A), z, PAD_NAXES) == B(PAD_A));   // not in front: the pads are not taken
    osk_ov_pad(1, 0, z, PAD_NAXES);
    front = 1;
    osk_ov_tick(ME);
    CHECK(ov_buf != 0);
    osk_ov_owner_gone(ME);
    CHECK(!osk_ov_is_open() && !ov_buf);
}

// ---- pictures --------------------------------------------------------------------------
static uint32_t scr[1920 * 1080];
static void backdrop(void)
{
    for (int y = 0; y < 1080; y++)
        for (int x = 0; x < 1920; x++) {
            unsigned r = 30 + x * 60 / 1920, g = 24 + y * 40 / 1080, b = 60 + (x + y) * 80 / 3000;
            if (((x / 240) + (y / 180)) % 2 == 0) { r += 30; g += 18; b += 40; }   // something to see through the glass
            scr[y * 1920 + x] = r << 16 | g << 8 | b;
        }
}
static void shot(const char *dir, const char *name)
{
    backdrop();
    for (unsigned j = 0; j < ov_h; j++)
        for (unsigned i = 0; i < ov_w; i++) {
            uint32_t s = ov_buf[j * ov_w + i], *d = &scr[(ov_y + (int)j) * 1920 + ov_x + (int)i];
            unsigned a = s >> 24;
            unsigned r = (((s >> 16) & 255) * a + ((*d >> 16) & 255) * (255 - a)) / 255;
            unsigned g = (((s >> 8) & 255) * a + ((*d >> 8) & 255) * (255 - a)) / 255;
            unsigned b = ((s & 255) * a + (*d & 255) * (255 - a)) / 255;
            *d = r << 16 | g << 8 | b;
        }
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fails++; return; }
    fprintf(f, "P6\n1920 1080\n255\n");
    for (int i = 0; i < 1920 * 1080; i++) { unsigned char p[3] = { (unsigned char)(scr[i] >> 16), (unsigned char)(scr[i] >> 8), (unsigned char)scr[i] }; fwrite(p, 1, 3, f); }
    fclose(f);
}

static void pictures(const char *dir)
{
    inputhint_note(PIN_HINT_DEV_PAD, PAD_KIND_XBOXONE, 0);
    layout = INPUT_KBD_UK;
    open_(PIN_OSK_SEARCH, PIN_OSK_F_PREVIEW, 0, "Search games", "Honkey Po");
    tap(PAD_DOWN); tap(PAD_RIGHT); tap(PAD_RIGHT);
    shot(dir, "osk_uk");
    tap(PAD_RT); tap(PAD_RT);                            // symbols
    shot(dir, "osk_uk_symbols");
    tap(PAD_LT);                                         // accents
    tap(PAD_X);
    shot(dir, "osk_uk_accents_shift");
    osk_ov_close(ME);
    layout = INPUT_KBD_DE;
    open_(PIN_OSK_TEXT, PIN_OSK_F_PREVIEW, 0, "Nachricht", "Gr\xC3\xBC\xC3\x9F" "e aus K\xC3\xB6ln");
    tap(PAD_UP); tap(PAD_LEFT);
    shot(dir, "osk_de");
    osk_ov_close(ME);
    layout = INPUT_KBD_UK;
    inputhint_note(PIN_HINT_DEV_KEYBOARD, 0, 0);
    open_(PIN_OSK_PASSWORD, PIN_OSK_F_PREVIEW, 63, "Wi-Fi password", "hunter2");
    shot(dir, "osk_password_keyboard_hints");
    osk_ov_close(ME);
    inputhint_note(PIN_HINT_DEV_PAD, PAD_KIND_PS5, 0);
    open_(PIN_OSK_EMAIL, 0, 0, "Email", "james@");
    shot(dir, "osk_email_no_preview");
    osk_ov_close(ME);
}

int main(int argc, char **argv)
{
    sysui_fonts_init();
    core();
    service();
    if (argc > 1) pictures(argv[1]);
    printf(fails ? "osk host test: %d FAILED\n" : "osk host test: all passed\n", fails);
    return fails != 0;
}
