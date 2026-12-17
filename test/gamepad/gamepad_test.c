// Host test for src/kernel/gamepad.c: HID report-descriptor parsing, the
// per-controller decoders, events and the logical-key mapping.
//   test/gamepad/build.sh
#include <stdio.h>
#include <string.h>
#include "gamepad.h"
#include "kbd.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define BT(x) (1u << (x))

// DirectInput-style pad: 12 buttons, X Y Z Rz (8-bit), hat with null state.
static const uint8_t desc_dinput[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01,
      0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x0C, 0x05,0x09, 0x19,0x01, 0x29,0x0C, 0x81,0x02,
      0x95,0x04, 0x81,0x03,
      0x05,0x01, 0x15,0x00, 0x26,0xFF,0x00, 0x75,0x08, 0x95,0x04,
      0x09,0x30, 0x09,0x31, 0x09,0x32, 0x09,0x35, 0x81,0x02,
      0x15,0x00, 0x25,0x07, 0x35,0x00, 0x46,0x3B,0x01, 0x65,0x14, 0x75,0x04, 0x95,0x01, 0x09,0x39, 0x81,0x42,
      0x75,0x04, 0x95,0x01, 0x81,0x03,
    0xC0 };

// Report-ID pad: signed 16-bit X Y Rx Ry, Z/Rz triggers 0..1023, hat 1..8, 16 buttons.
static const uint8_t desc_ids[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01, 0x85,0x03,
      0x16,0x00,0x80, 0x26,0xFF,0x7F, 0x75,0x10, 0x95,0x04,
      0x09,0x30, 0x09,0x31, 0x09,0x33, 0x09,0x34, 0x81,0x02,
      0x15,0x00, 0x26,0xFF,0x03, 0x75,0x10, 0x95,0x02, 0x09,0x32, 0x09,0x35, 0x81,0x02,
      0x15,0x01, 0x25,0x08, 0x75,0x04, 0x95,0x01, 0x09,0x39, 0x81,0x42,
      0x75,0x04, 0x81,0x03,
      0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x10, 0x05,0x09, 0x19,0x01, 0x29,0x10, 0x81,0x02,
    0xC0,
    0x06,0x00,0xFF, 0x09,0x01, 0xA1,0x01, 0x85,0x05, 0x75,0x08, 0x95,0x08, 0x09,0x01, 0x81,0x02, 0xC0 };

// Boot keyboard: must not be a pad.
static const uint8_t desc_kbd[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01,
    0x75,0x01, 0x95,0x08, 0x81,0x02, 0x95,0x01, 0x75,0x08, 0x81,0x01, 0x95,0x06, 0x75,0x08,
    0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00, 0xC0 };

static struct pad_state st(int s) { struct pad_state x; memset(&x, 0, sizeof x); gamepad_state(s, &x); return x; }

static void test_generic(void)
{
    CHECK(gamepad_hid_is_pad(desc_dinput, sizeof desc_dinput), "dinput is pad");
    CHECK(!gamepad_hid_is_pad(desc_kbd, sizeof desc_kbd), "keyboard is not a pad");
    CHECK(gamepad_kind(0x1234, 0x5678, 3, 0, 0) == PAD_KIND_NONE, "generic HID -> by descriptor");
    int s = gamepad_attach(PAD_KIND_GENERIC, 0x0079, 0x0006, desc_dinput, sizeof desc_dinput);
    CHECK(s == 0, "attach slot %d", s);
    uint8_t r[7] = { 0x01 | 0x02, 0x02, 128, 128, 128, 128, 0x0F };   // A, B, BACK(btn 9 = bit 8 -> byte1 bit0? no)
    // byte0 bits = buttons 1..8, byte1 low nibble = buttons 9..12
    r[0] = 0x01 | 0x20;           // btn1 (A), btn6 (RB)
    r[1] = 0x02;                  // btn10 (START)
    r[2] = 0; r[3] = 255; r[4] = 255; r[5] = 128; r[6] = 2;   // hat right
    gamepad_report(s, r, sizeof r);
    struct pad_state p = st(s);
    CHECK(p.buttons == (BT(PAD_A) | BT(PAD_RB) | BT(PAD_START) | BT(PAD_RIGHT)), "generic buttons %x", p.buttons);
    CHECK(p.axis[PAD_AX_LX] == -32768 && p.axis[PAD_AX_LY] == 32767, "generic L %d %d", p.axis[PAD_AX_LX], p.axis[PAD_AX_LY]);
    CHECK(p.axis[PAD_AX_RX] == 32767 && p.axis[PAD_AX_RY] > -200 && p.axis[PAD_AX_RY] < 200, "generic R %d %d", p.axis[PAD_AX_RX], p.axis[PAD_AX_RY]);
    r[6] = 0x0F; r[0] = 0x40 | 0x80; r[1] = 0;                 // hat null; btn7/8 = LT/RT digital
    gamepad_report(s, r, sizeof r);
    p = st(s);
    CHECK(!(p.buttons & (BT(PAD_RIGHT) | BT(PAD_UP))), "hat null");
    CHECK((p.buttons & BT(PAD_LT)) && p.axis[PAD_AX_LT] == 32767 && p.axis[PAD_AX_RT] == 32767, "digital triggers");
    gamepad_detach(s);

    s = gamepad_attach(PAD_KIND_GENERIC, 0x2dc8, 0x3106, desc_ids, sizeof desc_ids);
    CHECK(s == 0, "attach ids %d", s);
    uint8_t q[16] = { 0x03 };
    // X=-32768 Y=0 Rx=32767 Ry=1000, Z=1023 Rz=0, hat=1 (up), buttons 1+13 (A + GUIDE)
    q[1] = 0x00; q[2] = 0x80; q[3] = 0; q[4] = 0; q[5] = 0xFF; q[6] = 0x7F; q[7] = 0xE8; q[8] = 0x03;
    q[9] = 0xFF; q[10] = 0x03; q[11] = 0; q[12] = 0; q[13] = 0x01; q[14] = 0x01; q[15] = 0x10;
    gamepad_guide_taken();
    gamepad_report(s, q, sizeof q);
    p = st(s);
    CHECK(p.axis[PAD_AX_LX] == -32768 && p.axis[PAD_AX_RX] == 32767 && p.axis[PAD_AX_RY] == 1000, "ids axes %d %d %d", p.axis[PAD_AX_LX], p.axis[PAD_AX_RX], p.axis[PAD_AX_RY]);
    CHECK(p.axis[PAD_AX_LT] == 32767 && p.axis[PAD_AX_RT] == 0, "ids triggers %d %d", p.axis[PAD_AX_LT], p.axis[PAD_AX_RT]);
    CHECK((p.buttons & (BT(PAD_A) | BT(PAD_UP) | BT(PAD_LT))) == (BT(PAD_A) | BT(PAD_UP) | BT(PAD_LT)), "ids buttons %x", p.buttons);
    CHECK(gamepad_guide_taken() == 1, "guide counted");
    uint8_t other[9] = { 0x05, 1, 2, 3, 4, 5, 6, 7, 8 };      // vendor report: ignored
    gamepad_report(s, other, sizeof other);
    CHECK(st(s).axis[PAD_AX_LX] == -32768, "other report id ignored");
    gamepad_detach(s);
}

static void test_xbox360(void)
{
    CHECK(gamepad_kind(0x045e, 0x028e, 0xFF, 0x5D, 0x01) == PAD_KIND_XBOX360, "360 kind");
    int s = gamepad_attach(PAD_KIND_XBOX360, 0x045e, 0x028e, 0, 0);
    uint8_t o[64];
    unsigned n = gamepad_out_packet(s, o, sizeof o);
    CHECK(n == 3 && o[0] == 1 && o[1] == 3 && o[2] == 6 + s, "360 LED packet");
    CHECK(gamepad_out_packet(s, o, sizeof o) == 0, "360 one packet");
    uint8_t r[20] = { 0x00, 0x14, 0x01 | 0x10, 0x10 | 0x04, 255, 0, 0x00, 0x80, 0xFF, 0x7F, 0, 0, 0, 0 };
    gamepad_guide_taken();
    gamepad_report(s, r, 20);
    struct pad_state p = st(s);
    CHECK(p.buttons == (BT(PAD_UP) | BT(PAD_START) | BT(PAD_A) | BT(PAD_GUIDE) | BT(PAD_LT)), "360 buttons %x", p.buttons);
    CHECK(p.axis[PAD_AX_LX] == -32768 && p.axis[PAD_AX_LY] == -32768, "360 LY up -> negative (%d)", p.axis[PAD_AX_LY]);
    CHECK(p.axis[PAD_AX_LT] == 32767, "360 LT");
    CHECK(gamepad_guide_taken() == 1, "360 guide");
    // D-pad (report byte 2: up 01, down 02, left 04, right 08) -> logical arrows,
    // sticks centred: nothing else held (user report: pad Down "did nothing").
    static const struct { uint8_t bit; unsigned key; } dp[4] = {
        { 0x01, K_UP }, { 0x02, K_DOWN }, { 0x04, K_LEFT }, { 0x08, K_RIGHT } };
    for (int i = 0; i < 4; i++) {
        uint8_t d[20] = { 0x00, 0x14, dp[i].bit };
        gamepad_report(s, d, 20);
        CHECK(gamepad_keys() == dp[i].key, "360 d-pad %x -> keys %x", dp[i].bit, gamepad_keys());
    }
    uint8_t c[20] = { 0x00, 0x14 };
    gamepad_report(s, c, 20);
    CHECK(gamepad_keys() == 0, "360 released -> no keys (%x)", gamepad_keys());
    gamepad_detach(s);
}

static void set360(int s, uint8_t dpad, int16_t lx, int16_t ly_up)   // ly_up: 360 raw, up = +
{
    uint8_t d[20] = { 0x00, 0x14, dpad, 0, 0, 0,
                      (uint8_t)lx, (uint8_t)(lx >> 8), (uint8_t)ly_up, (uint8_t)(ly_up >> 8) };
    gamepad_report(s, d, 20);
}

// A stick that is off-centre from the start (drift / mis-decode) holds no
// arrow; after centring it works, with hysteresis; Up and Down never both.
static void test_stick_arrows(void)
{
    int s = gamepad_attach(PAD_KIND_XBOX360, 0x045e, 0x028e, 0, 0);
    set360(s, 0, 0, 30000);                         // pushed up before ever centred
    CHECK(gamepad_keys() == 0, "uncentred stick holds nothing (%x)", gamepad_keys());
    set360(s, 0, 300, -2000);                       // rest
    CHECK(gamepad_keys() == 0, "rest -> nothing (%x)", gamepad_keys());
    set360(s, 0, 0, 20000);
    CHECK(gamepad_keys() == K_UP, "stick up -> K_UP (%x)", gamepad_keys());
    set360(s, 0, 0, 12000);                         // between 8000 and 16000: still held
    CHECK(gamepad_keys() == K_UP, "hysteresis keeps K_UP (%x)", gamepad_keys());
    set360(s, 0, 0, 5000);
    CHECK(gamepad_keys() == 0, "back inside 8000 -> released (%x)", gamepad_keys());
    set360(s, 0x02, 0, 20000);                      // d-pad Down + stick Up
    CHECK((gamepad_keys() & (K_UP | K_DOWN)) == 0, "Up+Down together -> neither (%x)", gamepad_keys());
    gamepad_detach(s);
}

// Pad holding Down must not swallow the keyboard's presses (edges per device).
// Bumpers -> previous / next tab; analog triggers -> page up / down with
// hysteresis (on past 60 %, off below 30 %); both triggers -> neither.
static void rep360(int s, uint8_t b3, uint8_t lt, uint8_t rt)
{
    uint8_t d[20] = { 0x00, 0x14, 0, b3, lt, rt };
    gamepad_report(s, d, 20);
}
static void test_bumpers_triggers(void)
{
    int s = gamepad_attach(PAD_KIND_XBOX360, 0x045e, 0x028e, 0, 0);
    rep360(s, 0x01, 0, 0);
    CHECK(gamepad_keys() == K_TAB_PREV, "LB -> K_TAB_PREV (%x)", gamepad_keys());
    rep360(s, 0x02, 0, 0);
    CHECK(gamepad_keys() == K_TAB_NEXT, "RB -> K_TAB_NEXT (%x)", gamepad_keys());
    rep360(s, 0, 100, 0);                            // ~39 %: not yet
    CHECK(gamepad_keys() == 0, "LT 39%% -> nothing (%x)", gamepad_keys());
    rep360(s, 0, 200, 0);                            // ~78 %
    CHECK(gamepad_keys() == K_PAGE_UP, "LT 78%% -> K_PAGE_UP (%x)", gamepad_keys());
    rep360(s, 0, 100, 0);                            // back to 39 %: held (hysteresis)
    CHECK(gamepad_keys() == K_PAGE_UP, "LT 39%% still held (%x)", gamepad_keys());
    rep360(s, 0, 40, 0);                             // ~16 %: released
    CHECK(gamepad_keys() == 0, "LT released (%x)", gamepad_keys());
    rep360(s, 0, 0, 255);
    CHECK(gamepad_keys() == K_PAGE_DOWN, "RT -> K_PAGE_DOWN (%x)", gamepad_keys());
    rep360(s, 0, 255, 255);
    CHECK((gamepad_keys() & (K_PAGE_UP | K_PAGE_DOWN)) == 0, "both triggers -> neither (%x)", gamepad_keys());
    rep360(s, 0, 0, 0);
    CHECK(gamepad_keys() == 0, "idle (%x)", gamepad_keys());
    gamepad_detach(s);
}

static void test_merge_edges(void)
{
    int s = gamepad_attach(PAD_KIND_XBOX360, 0x045e, 0x028e, 0, 0);
    set360(s, 0, 0, 0);
    gamepad_merge_keys(0);
    set360(s, 0x02, 0, 0);                          // pad holds Down
    unsigned k0 = gamepad_merge_keys(0);
    CHECK(k0 == K_DOWN, "pad Down held (%x)", k0);
    unsigned k1 = gamepad_merge_keys(K_UP);         // keyboard presses Up
    CHECK(k1 & K_UP, "keyboard Up shows while pad holds Down (%x)", k1);
    gamepad_merge_keys(0);
    unsigned k2 = gamepad_merge_keys(K_DOWN);       // keyboard presses Down too
    CHECK(!(k2 & K_DOWN), "keyboard Down: one poll released (%x)", k2);
    unsigned k3 = gamepad_merge_keys(K_DOWN);
    CHECK(k3 & K_DOWN, "...then pressed again = an edge (%x)", k3);
    set360(s, 0, 0, 0);
    gamepad_merge_keys(0);
    gamepad_detach(s);
}

static void test_xboxone(void)
{
    CHECK(gamepad_kind(0x045e, 0x0b12, 0xFF, 0x47, 0xD0) == PAD_KIND_XBOXONE, "one kind");
    int s = gamepad_attach(PAD_KIND_XBOXONE, 0x045e, 0x02ea, 0, 0);
    uint8_t o[64];
    unsigned n = gamepad_out_packet(s, o, sizeof o);
    CHECK(n == 5 && o[0] == 0x05 && o[1] == 0x20 && o[2] != 0 && o[3] == 1 && o[4] == 0, "power on");
    n = gamepad_out_packet(s, o, sizeof o);
    CHECK(n == 5 && o[3] == 0x0f && o[4] == 0x06, "S init");
    uint8_t r[18] = { 0x20, 0x00, 0x05, 0x0e, 0x10 | 0x08, 0x04 | 0x10, 0xFF, 0x03, 0, 0, 0xFF, 0x7F, 0x00, 0x80, 0, 0, 0, 0 };
    gamepad_report(s, r, sizeof r);
    struct pad_state p = st(s);
    CHECK(p.buttons == (BT(PAD_A) | BT(PAD_BACK) | BT(PAD_LEFT) | BT(PAD_LB) | BT(PAD_LT)), "one buttons %x", p.buttons);
    CHECK(p.axis[PAD_AX_LT] == 32767 && p.axis[PAD_AX_LX] == 32767 && p.axis[PAD_AX_LY] == 32767, "one axes");
    uint8_t g[6] = { 0x07, 0x30, 0x42, 0x02, 0x01, 0x5b };
    gamepad_guide_taken();
    gamepad_report(s, g, sizeof g);
    CHECK(gamepad_guide_taken() == 1, "one guide");
    n = gamepad_out_packet(s, o, sizeof o);
    CHECK(n == 13 && o[0] == 0x01 && o[2] == 0x42 && o[5] == 0x07, "guide ack");
    gamepad_detach(s);
}

static void test_playstation(void)
{
    CHECK(gamepad_kind(0x054c, 0x09cc, 3, 0, 0) == PAD_KIND_PS4, "ds4 kind");
    CHECK(gamepad_kind(0x054c, 0x0ce6, 3, 0, 0) == PAD_KIND_PS5, "ds5 kind");
    int s = gamepad_attach(PAD_KIND_PS4, 0x054c, 0x09cc, 0, 0);
    uint8_t r[64] = { 0x01, 128, 255, 0, 128, 0x20 | 0x06, 0x01 | 0x20, 0x01, 0, 200 };
    gamepad_report(s, r, 64);
    struct pad_state p = st(s);
    CHECK(p.buttons == (BT(PAD_A) | BT(PAD_LEFT) | BT(PAD_LB) | BT(PAD_START) | BT(PAD_GUIDE) | BT(PAD_RT)), "ds4 %x", p.buttons);
    CHECK(p.axis[PAD_AX_LY] > 32000 && p.axis[PAD_AX_RX] == -32768, "ds4 axes");
    gamepad_detach(s);
    s = gamepad_attach(PAD_KIND_PS5, 0x054c, 0x0ce6, 0, 0);
    uint8_t d[64] = { 0x01, 0, 128, 128, 128, 255, 0, 7, 0x80 | 0x08, 0x10, 0x02 };
    gamepad_report(s, d, 64);
    p = st(s);
    CHECK(p.buttons == (BT(PAD_Y) | BT(PAD_BACK) | BT(PAD_MISC) | BT(PAD_LT)), "ds5 %x", p.buttons);
    CHECK(p.axis[PAD_AX_LX] == -32768 && p.axis[PAD_AX_LT] == 32767, "ds5 axes");
    gamepad_detach(s);
}

static void test_switch(void)
{
    int s = gamepad_attach(PAD_KIND_SWITCH, 0x057e, 0x2009, 0, 0);
    uint8_t o[64];
    CHECK(gamepad_out_packet(s, o, 64) == 2 && o[0] == 0x80 && o[1] == 0x02, "sw handshake");
    CHECK(gamepad_out_packet(s, o, 64) == 2 && o[1] == 0x04, "sw no timeout");
    CHECK(gamepad_out_packet(s, o, 64) == 12 && o[10] == 0x03 && o[11] == 0x30, "sw mode 0x30");
    uint8_t r[49] = { 0x30, 0, 0x90, 0x04, 0x02, 0x02, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80 };
    // left stick x=0x800 y=0x800 (centre), right x=0 y=0x800
    r[6] = 0x00; r[7] = 0x08; r[8] = 0x80; r[9] = 0x00; r[10] = 0x00; r[11] = 0x80;
    gamepad_report(s, r, sizeof r);
    struct pad_state p = st(s);
    CHECK(p.buttons == (BT(PAD_A) | BT(PAD_START) | BT(PAD_UP)), "switch %x", p.buttons);
    CHECK(p.axis[PAD_AX_LX] == 0 && p.axis[PAD_AX_LY] == 0 && p.axis[PAD_AX_RX] == -32768, "switch axes %d %d %d", p.axis[PAD_AX_LX], p.axis[PAD_AX_LY], p.axis[PAD_AX_RX]);
    gamepad_detach(s);
}

// The device used last (input_last_device, which picks the button glyphs):
// gamepad_report tells usbhid.c for every real pad. Bluetooth pads come
// through the same call as USB ones, so they must count the same way.
static int noted, noted_kind;
void input_note_pad(int kind) { noted++; noted_kind = kind; }
static void test_last_used(void)
{
    int sw = gamepad_attach_src(PAD_KIND_SWITCH, 0x057e, 0x2009, 0, 0, PAD_SRC_BLUETOOTH);
    int xb = gamepad_attach_src(PAD_KIND_XBOX360, 0x045e, 0x028e, 0, 0, PAD_SRC_USB);
    uint8_t idle[49] = { 0x30, 0, 0x90, 0x00, 0x00, 0x00, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80 };
    uint8_t press[49] = { 0x30, 0, 0x90, 0x04, 0x00, 0x00, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80 };
    uint8_t stick[49] = { 0x30, 0, 0x90, 0x00, 0x00, 0x00, 0xff, 0x0f, 0x80, 0x00, 0x08, 0x80 };
    noted = 0; noted_kind = 0;
    gamepad_report(sw, idle, sizeof idle);
    CHECK(noted == 0, "a Bluetooth pad at rest is not 'used' (%d)", noted);
    gamepad_report(sw, press, sizeof press);
    CHECK(noted == 1 && noted_kind == PAD_KIND_SWITCH, "a press on a Bluetooth pad is noted with its kind (%d, %d)", noted, noted_kind);
    gamepad_report(sw, press, sizeof press);
    CHECK(noted == 1, "a held button is not noted again");
    gamepad_report(sw, idle, sizeof idle);
    CHECK(noted == 1, "nor is its release");
    gamepad_report(sw, stick, sizeof stick);
    CHECK(noted == 2 && noted_kind == PAD_KIND_SWITCH, "a stick pushed past the deadzone is");
    gamepad_report(sw, stick, sizeof stick);
    CHECK(noted == 2, "a stick held there is not noted again");
    uint8_t x[20] = { 0x00, 0x14, 0x00, 0x10 };                 // Xbox 360: A
    gamepad_report(xb, x, sizeof x);
    CHECK(noted == 3 && noted_kind == PAD_KIND_XBOX360, "a USB pad pressed after it takes over (%d)", noted_kind);
    gamepad_report(sw, idle, sizeof idle); gamepad_report(sw, press, sizeof press);
    CHECK(noted == 4 && noted_kind == PAD_KIND_SWITCH, "and the Bluetooth pad takes it back");
    uint8_t junk[3] = { 0x99, 1, 2 };
    gamepad_report(sw, junk, sizeof junk);
    CHECK(noted == 4, "a report that does not decode is not a use");
    gamepad_detach(sw); gamepad_detach(xb);
}

// A Bluetooth pad (agent G): source reported, no USB init / ack packets.
static void test_bluetooth_source(void)
{
    uint32_t cur = gamepad_cursor();
    int s = gamepad_attach_src(PAD_KIND_SWITCH, 0x057e, 0x2009, 0, 0, PAD_SRC_BLUETOOTH);
    uint8_t o[64];
    CHECK(s >= 0 && gamepad_source(s) == PAD_SRC_BLUETOOTH, "bt source %d", gamepad_source(s));
    CHECK(gamepad_out_packet(s, o, 64) == 0, "bt: no USB handshake queued");
    struct pad_event ev[8];
    int n = gamepad_events(&cur, ev, 8), added = 0;
    for (int i = 0; i < n; i++) if (ev[i].type == PADEV_ADDED && ev[i].value == PAD_SRC_BLUETOOTH) added++;
    CHECK(added == 1, "PADEV_ADDED says Bluetooth");
    uint8_t r[49] = { 0x30, 0, 0x90, 0x04, 0x02, 0x02, 0x00, 0x08, 0x80, 0x00, 0x08, 0x80 };
    gamepad_report(s, r, sizeof r);
    CHECK(st(s).buttons & BT(PAD_A), "bt Switch 0x30 report decoded");
    CHECK(gamepad_out_packet(s, o, 64) == 0, "bt: no acks");
    gamepad_detach(s);
    int u = gamepad_attach(PAD_KIND_SWITCH, 0x057e, 0x2009, 0, 0);
    CHECK(gamepad_source(u) == PAD_SRC_USB && gamepad_out_packet(u, o, 64) == 2, "USB unchanged");
    gamepad_detach(u);
}

static void test_events_keys_slots(void)
{
    uint32_t cur = gamepad_cursor();
    int a = gamepad_attach(PAD_KIND_XBOX360, 1, 1, 0, 0);
    int b = gamepad_attach(PAD_KIND_PS4, 0x054c, 0x05c4, 0, 0);
    int c = gamepad_attach(PAD_KIND_PS4, 0x054c, 0x05c4, 0, 0);
    int d = gamepad_attach(PAD_KIND_PS4, 0x054c, 0x05c4, 0, 0);
    int e = gamepad_attach(PAD_KIND_PS4, 0x054c, 0x05c4, 0, 0);
    CHECK(a == 0 && b == 1 && c == 2 && d == 3 && e == 4, "physical slots %d %d %d %d %d", a, b, c, d, e);
    for(int sl=5;sl<PAD_MAX;sl++)CHECK(gamepad_attach(PAD_KIND_PS4,0x054c,0x05c4,0,0)==sl,"slot %d",sl);
    CHECK(gamepad_attach(PAD_KIND_PS4,0x054c,0x05c4,0,0)==-1,"eight slot limit");
    CHECK(gamepad_count() == PAD_MAX, "count");
    gamepad_detach(c);
    CHECK(gamepad_attach(PAD_KIND_PS4, 0x054c, 0x05c4, 0, 0) == 2, "slot reuse");
    uint8_t r[20] = { 0x00, 0x14, 0x08, 0x20 };                  // right + B
    gamepad_report(a, r, 20);
    CHECK(gamepad_keys() == (K_RIGHT | K_ESC), "keys %x", gamepad_keys());
    struct pad_event ev[32];
    int n = gamepad_events(&cur, ev, 32);
    int added = 0, right_down = 0;
    for (int i = 0; i < n; i++) {
        if (ev[i].type == PADEV_ADDED) added++;
        if (ev[i].type == PADEV_BUTTON && ev[i].slot == a && ev[i].code == PAD_RIGHT && ev[i].value == 1) right_down = 1;
    }
    CHECK(added == PAD_MAX+1 && right_down, "events added=%d right=%d n=%d", added, right_down, n);
    // small stick jitter -> no axis events
    r[2] = 0; r[3] = 0; r[6] = 50;
    gamepad_report(a, r, 20);
    n = gamepad_events(&cur, ev, 32);
    int axis = 0, up = 0;
    for (int i = 0; i < n; i++) { if (ev[i].type == PADEV_AXIS) axis++; if (ev[i].type == PADEV_BUTTON && !ev[i].value) up++; }
    CHECK(axis == 0 && up == 2, "jitter axis=%d ups=%d", axis, up);
    // left stick down -> K_DOWN; detach releases
    r[8] = 0x00; r[9] = 0x80;                                    // LY = -32768 raw (down)
    gamepad_report(a, r, 20);
    CHECK(gamepad_keys() & K_DOWN, "stick down");
    // overflow: cursor jumps forward
    uint32_t old = gamepad_cursor();
    for (int i = 0; i < 300; i++) { r[3] = (uint8_t)(i & 1 ? 0x10 : 0); gamepad_report(a, r, 20); }
    n = gamepad_events(&old, ev, 32);
    CHECK(n == 32 && gamepad_cursor() - old == 256 - 32, "overflow handling");
    for (int s = 0; s < PAD_MAX; s++) gamepad_detach(s);
    CHECK(gamepad_count() == 0 && gamepad_keys() == 0, "all gone");
}

// Home is the OS's only: Guide (USB, Bluetooth and virtual pads alike, all
// committed here) is never a program's event, pressed, released or held.
static void test_guide_never_an_event(void)
{
    int s = gamepad_attach_virtual(PAD_KIND_XBOXONE, -1);
    CHECK(s >= 0, "virtual pad for the Guide test");
    uint32_t cur = gamepad_cursor();
    int16_t ax[PAD_NAXES] = { 0 };
    gamepad_guide_taken();
    gamepad_set_state(s, BT(PAD_GUIDE), ax);                 // Guide down
    gamepad_set_state(s, BT(PAD_GUIDE) | BT(PAD_A), ax);     // A while Guide is held
    gamepad_set_state(s, BT(PAD_A), ax);                     // Guide up
    gamepad_set_state(s, 0, ax);
    struct pad_event e[32];
    int n = gamepad_events(&cur, e, 32), guide = 0, a = 0;
    for (int i = 0; i < n; i++) if (e[i].type == PADEV_BUTTON) { if (e[i].code == PAD_GUIDE) guide++; if (e[i].code == PAD_A) a++; }
    CHECK(guide == 0, "Guide never reaches a program as an event (%d)", guide);
    CHECK(a == 2, "the other buttons still do (A down + up: %d)", a);
    CHECK(gamepad_guide_taken() == 1, "the OS counted the Guide press");
    gamepad_detach(s);
    n = gamepad_events(&cur, e, 32);
    for (int i = 0; i < n; i++) CHECK(!(e[i].type == PADEV_BUTTON && e[i].code == PAD_GUIDE), "no Guide up on detach");
}

int main(void)
{
    test_generic();
    test_xbox360();
    test_stick_arrows();
    test_merge_edges();
    test_bumpers_triggers();
    test_xboxone();
    test_playstation();
    test_switch();
    test_bluetooth_source();
    test_last_used();
    test_events_keys_slots();
    test_guide_never_an_event();
    printf(fails ? "gamepad_test: %d FAILED\n" : "gamepad_test: all passed\n", fails);
    return fails != 0;
}
