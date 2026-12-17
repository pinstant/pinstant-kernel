#include "subsystem_guard.h"
// gamepad.c - USB gamepad report decoding and standard mapping (see gamepad.h).
// GPL-2.0-or-later. Protocol facts from Linux (GPL-2.0): xpad.c (Xbox 360 report
// layout, Xbox One GIP power-on / init / guide-ack packets), hid-playstation.c
// (DualShock 4 / DualSense USB input reports), hid-nintendo.c (Switch Pro USB
// handshake, 0x30 full report). The HID report-descriptor parser is written
// from the USB HID 1.11 spec and HID Usage Tables.

#include <string.h>
#include "gamepad.h"
#if !defined(HOST) || defined(INPUTDEV_HOST_HOOKS)
#include "inputdev.h"
#else
#define inputdev_pad(...) ((void)0)
#define inputdev_pad_gone(...) ((void)0)
#define inputdev_pad_swap(...) 0
#endif
#include "kbd.h"
#include "usbhid.h"           // input_note_physical (agent E)
#include "touchpad.h"         // gamepad_touch_hook (agent G)

#define B(x) (1u << (x))

struct pad {
    int kind,muted,last_led_player;
    struct pad_state st;
    struct hid_map map;                // PAD_KIND_GENERIC
    uint8_t out[4][64];                // pending OUT packets
    uint8_t outlen[4];
    int nout;
    uint8_t seq;                       // GIP sequence
    int analog_triggers;
    int source;                        // PAD_SRC_USB / PAD_SRC_VIRTUAL (vinput.c)
    int stick_ok;                      // left stick seen centred since attach
    unsigned stick_keys;               // arrows the stick holds (hysteresis)
    unsigned trig_keys;                // K_PAGE_* the triggers hold (hysteresis)
    int swap;                          // Nintendo button layout: A/B and X/Y swapped
};
static struct pad pads[PAD_MAX];
static void commit(int slot, struct pad_state *sp);
static int guide_count, last_swap;

// ------------------------------------------------------------- events ----
#define EVQ 256
static struct pad_event evq[EVQ];
static uint32_t ev_head;               // total events ever written

static void emit(int type, int slot, int code, int value)
{
    struct pad_event *e = &evq[ev_head % EVQ];
    e->type = (uint8_t)type; e->slot = (uint8_t)slot; e->code = (uint16_t)code; e->value = value;
    ev_head++;
}

uint32_t gamepad_cursor(void) {
    USB_GUARD; return ev_head; }

int gamepad_events(uint32_t *cursor, struct pad_event *out, int max)
{
    USB_GUARD;
    if (ev_head - *cursor > EVQ) *cursor = ev_head - EVQ;   // overflowed: drop the oldest
    int n = 0;
    while (*cursor != ev_head && n < max) out[n++] = evq[(*cursor)++ % EVQ];
    return n;
}

// ---------------------------------------------------------- matching ----
int gamepad_kind(uint16_t vid, uint16_t pid, uint8_t cls, uint8_t sub, uint8_t proto)
{
    USB_GUARD;
    if (cls == 0xFF && sub == 0x5D && proto == 0x01) return PAD_KIND_XBOX360;
    if (cls == 0xFF && sub == 0x47 && proto == 0xD0) return PAD_KIND_XBOXONE;
    if (cls != 3) return PAD_KIND_NONE;
    if (vid == 0x054C && (pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0)) return PAD_KIND_PS4;
    if (vid == 0x054C && (pid == 0x0CE6 || pid == 0x0DF2)) return PAD_KIND_PS5;
    if (vid == 0x057E && pid == 0x2009) return PAD_KIND_SWITCH;
    return PAD_KIND_NONE;              // decide by report descriptor
}

static void queue_out(struct pad *p, const uint8_t *d, unsigned n)
{
    if (p->nout >= 4 || n > 64) return;
    for (unsigned i = 0; i < n; i++) p->out[p->nout][i] = d[i];
    p->outlen[p->nout++] = (uint8_t)n;
}

static void gip_out(struct pad *p, const uint8_t *d, unsigned n)
{
    uint8_t b[16];
    for (unsigned i = 0; i < n; i++) b[i] = d[i];
    b[2] = ++p->seq ? p->seq : ++p->seq;   // GIP sequence, never 0
    queue_out(p, b, n);
}

int gamepad_attach(int kind, uint16_t vid, uint16_t pid, const uint8_t *rdesc, unsigned rlen)
{
    USB_GUARD;
    return gamepad_attach_src(kind, vid, pid, rdesc, rlen, PAD_SRC_USB);
}

// src PAD_SRC_BLUETOOTH (agent G's bt_pads, reports already in the USB
// layouts): no USB init / ack packets, PADEV_ADDED says Bluetooth.
int gamepad_attach_src(int kind, uint16_t vid, uint16_t pid, const uint8_t *rdesc, unsigned rlen, int src)
{
    USB_GUARD;
    int s = -1;
    for (int i = 0; i < PAD_MAX; i++) if (!pads[i].kind) { s = i; break; }
    if (s < 0 || !kind) return -1;
    struct pad *p = &pads[s];
    *p = (struct pad){ 0 };
    if (kind == PAD_KIND_GENERIC && hid_parse_pad(rdesc, rlen, &p->map) <= 0) return -1;
    p->kind = kind;
    p->st.kind = (uint16_t)kind; p->st.vid = vid; p->st.pid = pid;
    if (kind == PAD_KIND_GENERIC)
        for (int i = 0; i < p->map.nfields; i++) if (p->map.f[i].role == GF_TRIGGER) p->analog_triggers = 1;
    p->source = src == PAD_SRC_BLUETOOTH ? PAD_SRC_BLUETOOTH : PAD_SRC_USB;
    if (p->source == PAD_SRC_BLUETOOTH) {
        // nothing to send: bt_pads.c sets the pad up over the air
    } else if (kind == PAD_KIND_XBOX360) {
        const uint8_t led[3] = { 0x01, 0x03, (uint8_t)(0x06 + s) };   // player 1..4 LED
        queue_out(p, led, 3);
    } else if (kind == PAD_KIND_XBOXONE) {
        static const uint8_t power_on[] = { 0x05, 0x20, 0x00, 0x01, 0x00 };
        static const uint8_t s_init[]   = { 0x05, 0x20, 0x00, 0x0f, 0x06 };
        static const uint8_t hori_ack[] = { 0x01, 0x20, 0x00, 0x09, 0x00, 0x04, 0x20, 0x3a, 0x00, 0x00, 0x00, 0x80, 0x00 };
        static const uint8_t pdp_led[]  = { 0x0a, 0x20, 0x00, 0x03, 0x00, 0x01, 0x14 };
        static const uint8_t pdp_auth[] = { 0x06, 0x20, 0x00, 0x02, 0x01, 0x00 };
        if ((vid == 0x0e6f && pid == 0x0165) || (vid == 0x0f0d && pid == 0x0067)) gip_out(p, hori_ack, sizeof hori_ack);
        gip_out(p, power_on, sizeof power_on);
        if (vid == 0x045e && (pid == 0x02ea || pid == 0x0b00)) gip_out(p, s_init, sizeof s_init);
        if (vid == 0x0e6f) { gip_out(p, pdp_led, sizeof pdp_led); gip_out(p, pdp_auth, sizeof pdp_auth); }
    } else if (kind == PAD_KIND_SWITCH) {
        static const uint8_t hs[2] = { 0x80, 0x02 }, notimeout[2] = { 0x80, 0x04 };
        // subcommand 0x03 (input report mode) = 0x30 (standard full)
        static const uint8_t mode30[12] = { 0x01, 0x00, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40, 0x03, 0x30 };
        queue_out(p, hs, 2); queue_out(p, notimeout, 2); queue_out(p, mode30, 12);
    }
    inputdev_pad(s,0,p->st.axis,kind,p->source);
    emit(PADEV_ADDED, s, kind, p->source);
    return s;
}

// A virtual pad (vinput.c): a slot like a USB one, fed whole states.
int gamepad_attach_virtual(int kind, int want)
{
    USB_GUARD;
    if (kind <= PAD_KIND_NONE || kind > PAD_KIND_SWITCH) kind = PAD_KIND_XBOXONE;
    int s = -1;
    if (want >= 0 && want < PAD_MAX) { if (!pads[want].kind) s = want; }
    else for (int i = 0; i < PAD_MAX; i++) if (!pads[i].kind) { s = i; break; }
    if (s < 0) return -1;
    struct pad *p = &pads[s];
    *p = (struct pad){ 0 };
    p->kind = kind;
    p->st.kind = (uint16_t)kind;
    p->analog_triggers = 1;
    p->source = PAD_SRC_VIRTUAL;
    inputdev_pad(s,0,p->st.axis,kind,PAD_SRC_VIRTUAL);
    emit(PADEV_ADDED, s, kind, PAD_SRC_VIRTUAL);
    return s;
}

int gamepad_set_state(int slot, uint32_t buttons, const int16_t axis[PAD_NAXES])
{
    USB_GUARD;
    if (slot < 0 || slot >= PAD_MAX || !pads[slot].kind || pads[slot].source != PAD_SRC_VIRTUAL) return -1;
    struct pad_state s = pads[slot].st;
    s.buttons = buttons & ((1u << PAD_NBUTTONS) - 1);
    for (int a = 0; a < PAD_NAXES; a++) s.axis[a] = axis[a];
    commit(slot, &s);
    return 0;
}

int gamepad_source(int slot) {
    USB_GUARD; return slot >= 0 && slot < PAD_MAX && pads[slot].kind ? pads[slot].source : -1; }

void gamepad_detach(int s)
{
    USB_GUARD;
    if (s < 0 || s >= PAD_MAX || !pads[s].kind) return;
#ifndef HOST
    gamepad_touch_gone(s);                    // (agent G) a held touchpad click is released too
#endif
    // release everything that was held so consumers see the ups
    for (int b = 0; b < PAD_NBUTTONS; b++)
        if (pads[s].st.buttons & B(b) && b != PAD_GUIDE) emit(PADEV_BUTTON, s, b, 0);
    inputdev_pad_gone(s);
    pads[s].kind = 0;
    pads[s].st = (struct pad_state){ 0 };
    emit(PADEV_REMOVED, s, 0, 0);
}

unsigned gamepad_out_packet(int s, uint8_t *buf, unsigned cap)
{
    USB_GUARD;
    if (s < 0 || s >= PAD_MAX || !pads[s].kind) return 0;
#if !defined(HOST) || defined(INPUTDEV_HOST_HOOKS)
    if(pads[s].source==PAD_SRC_USB&&pads[s].kind==PAD_KIND_PS4&&pads[s].nout<4){
        int player=inputdev_pad_player(s);
        if(player>0&&player!=pads[s].last_led_player){uint8_t rgb[3],packet[32]={5,7};inputdev_player_colour(player,rgb);memcpy(packet+6,rgb,3);queue_out(&pads[s],packet,sizeof packet);pads[s].last_led_player=player;}
    }
#endif
    if(!pads[s].nout)return 0;
    struct pad *p = &pads[s];
    if (p->source == PAD_SRC_BLUETOOTH) { p->nout = 0; return 0; }   // USB acks mean nothing over the air
    unsigned n = p->outlen[0];
    if (n > cap) n = cap;
    for (unsigned i = 0; i < n; i++) buf[i] = p->out[0][i];
    for (int k = 1; k < p->nout; k++) {
        for (int i = 0; i < 64; i++) p->out[k - 1][i] = p->out[k][i];
        p->outlen[k - 1] = p->outlen[k];
    }
    p->nout--;
    return n;
}

int gamepad_count(void)
{
    USB_GUARD;
    int n = 0;
    for (int i = 0; i < PAD_MAX; i++) if (pads[i].kind) n++;
    return n;
}

int gamepad_state(int s, struct pad_state *out)
{
    USB_GUARD;
    if (s < 0 || s >= PAD_MAX || !pads[s].kind) return -1;
    *out = pads[s].st;
    return 0;
}

// ------------------------------------------------------------ helpers ----
static inline int16_t le16(const uint8_t *d) { return (int16_t)(d[0] | d[1] << 8); }
static inline int16_t inv(int16_t v) { return (int16_t)~v; }            // flip Y: up+ -> down+
static inline int16_t u8axis(uint8_t v) { return (int16_t)(((int)v - 128) * 256 + (v > 128 ? (v - 128) * 2 : 0)); }
static inline int16_t u8trig(uint8_t v) { return (int16_t)(v * 32767 / 255); }

static uint32_t hat_bits(int h)        // 0 = up, clockwise, 8 directions; else centred
{
    static const uint32_t t[8] = {
        B(PAD_UP), B(PAD_UP) | B(PAD_RIGHT), B(PAD_RIGHT), B(PAD_DOWN) | B(PAD_RIGHT),
        B(PAD_DOWN), B(PAD_DOWN) | B(PAD_LEFT), B(PAD_LEFT), B(PAD_UP) | B(PAD_LEFT) };
    return h >= 0 && h < 8 ? t[h] : 0;
}

static uint32_t ps_face(uint8_t b)     // DS4 byte 5 / DS5 byte 8: hat + face buttons
{
    uint32_t k = hat_bits(b & 0x0f);
    if (b & 0x10) k |= B(PAD_X);       // square
    if (b & 0x20) k |= B(PAD_A);       // cross
    if (b & 0x40) k |= B(PAD_B);       // circle
    if (b & 0x80) k |= B(PAD_Y);       // triangle
    return k;
}
static uint32_t ps_shoulder(uint8_t b) // DS4 byte 6 / DS5 byte 9
{
    uint32_t k = 0;
    if (b & 0x01) k |= B(PAD_LB);
    if (b & 0x02) k |= B(PAD_RB);
    if (b & 0x04) k |= B(PAD_LT);
    if (b & 0x08) k |= B(PAD_RT);
    if (b & 0x10) k |= B(PAD_BACK);    // share / create
    if (b & 0x20) k |= B(PAD_START);   // options
    if (b & 0x40) k |= B(PAD_LS);
    if (b & 0x80) k |= B(PAD_RS);
    return k;
}

static int16_t sw_axis(int v, int flip)  // 12-bit Switch stick, centre ~2048, travel ~ +-1600
{
    int x = (v - 2048) * 21;
    if (flip) x = -x;
    return (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
}

// --------------------------------------------------- per-kind decoders ----
// Each returns 1 if `st` was updated from this report.
static int dec_360(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    (void)p;
    if (n < 14 || d[0] != 0x00) return 0;
    uint32_t k = 0;
    static const uint8_t m2[8] = { PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_START, PAD_BACK, PAD_LS, PAD_RS };
    static const uint8_t m3[8] = { PAD_LB, PAD_RB, PAD_GUIDE, 0xff, PAD_A, PAD_B, PAD_X, PAD_Y };
    for (int i = 0; i < 8; i++) {
        if (d[2] & B(i)) k |= B(m2[i]);
        if ((d[3] & B(i)) && m3[i] != 0xff) k |= B(m3[i]);
    }
    s->axis[PAD_AX_LT] = u8trig(d[4]);
    s->axis[PAD_AX_RT] = u8trig(d[5]);
    s->axis[PAD_AX_LX] = le16(d + 6);
    s->axis[PAD_AX_LY] = inv(le16(d + 8));
    s->axis[PAD_AX_RX] = le16(d + 10);
    s->axis[PAD_AX_RY] = inv(le16(d + 12));
    s->buttons = k;
    return 1;
}

static int dec_gip(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    if (n >= 5 && d[0] == 0x07) {                        // guide button (virtual key)
        if (d[1] == 0x30) {                              // ACK | INTERNAL: must be acked
            static const uint8_t ack[13] = { 0x01, 0x20, 0x00, 0x09, 0x00, 0x07, 0x20, 0x02, 0, 0, 0, 0, 0 };
            uint8_t a[13];
            for (int i = 0; i < 13; i++) a[i] = ack[i];
            a[2] = d[2];
            queue_out(p, a, 13);
        }
        s->buttons = (s->buttons & ~B(PAD_GUIDE)) | ((d[4] & 3) ? B(PAD_GUIDE) : 0);
        return 1;
    }
    if (n < 18 || d[0] != 0x20) return 0;
    uint32_t k = s->buttons & B(PAD_GUIDE);
    if (d[4] & 0x04) k |= B(PAD_START);
    if (d[4] & 0x08) k |= B(PAD_BACK);
    if (d[4] & 0x10) k |= B(PAD_A);
    if (d[4] & 0x20) k |= B(PAD_B);
    if (d[4] & 0x40) k |= B(PAD_X);
    if (d[4] & 0x80) k |= B(PAD_Y);
    if (d[5] & 0x01) k |= B(PAD_UP);
    if (d[5] & 0x02) k |= B(PAD_DOWN);
    if (d[5] & 0x04) k |= B(PAD_LEFT);
    if (d[5] & 0x08) k |= B(PAD_RIGHT);
    if (d[5] & 0x10) k |= B(PAD_LB);
    if (d[5] & 0x20) k |= B(PAD_RB);
    if (d[5] & 0x40) k |= B(PAD_LS);
    if (d[5] & 0x80) k |= B(PAD_RS);
    int lt = (uint16_t)le16(d + 6), rt = (uint16_t)le16(d + 8);   // 0..1023
    s->axis[PAD_AX_LT] = (int16_t)(lt >= 1023 ? 32767 : lt * 32);
    s->axis[PAD_AX_RT] = (int16_t)(rt >= 1023 ? 32767 : rt * 32);
    s->axis[PAD_AX_LX] = le16(d + 10);
    s->axis[PAD_AX_LY] = inv(le16(d + 12));
    s->axis[PAD_AX_RX] = le16(d + 14);
    s->axis[PAD_AX_RY] = inv(le16(d + 16));
    s->buttons = k;
    return 1;
}

static int dec_ps4(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    (void)p;
    if (n < 10 || d[0] != 0x01) return 0;
    s->axis[PAD_AX_LX] = u8axis(d[1]); s->axis[PAD_AX_LY] = u8axis(d[2]);
    s->axis[PAD_AX_RX] = u8axis(d[3]); s->axis[PAD_AX_RY] = u8axis(d[4]);
    uint32_t k = ps_face(d[5]) | ps_shoulder(d[6]);
    if (d[7] & 0x01) k |= B(PAD_GUIDE);
    if (d[7] & 0x02) k |= B(PAD_MISC);
    s->axis[PAD_AX_LT] = u8trig(d[8]); s->axis[PAD_AX_RT] = u8trig(d[9]);
    s->buttons = k;
    return 1;
}

static int dec_ps5(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    (void)p;
    if (n < 11 || d[0] != 0x01) return 0;
    s->axis[PAD_AX_LX] = u8axis(d[1]); s->axis[PAD_AX_LY] = u8axis(d[2]);
    s->axis[PAD_AX_RX] = u8axis(d[3]); s->axis[PAD_AX_RY] = u8axis(d[4]);
    s->axis[PAD_AX_LT] = u8trig(d[5]); s->axis[PAD_AX_RT] = u8trig(d[6]);
    uint32_t k = ps_face(d[8]) | ps_shoulder(d[9]);
    if (d[10] & 0x01) k |= B(PAD_GUIDE);
    if (d[10] & 0x02) k |= B(PAD_MISC);
    s->buttons = k;
    return 1;
}

static int dec_switch(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    (void)p;
    if (n < 12 || d[0] != 0x30) return 0;          // (0x81 replies, 0x21 subcommand replies ignored)
    uint32_t k = 0;
    // positional: Nintendo B (bottom) = A, A (right) = B, Y (left) = X, X (top) = Y
    if (d[3] & 0x01) k |= B(PAD_X);
    if (d[3] & 0x02) k |= B(PAD_Y);
    if (d[3] & 0x04) k |= B(PAD_A);
    if (d[3] & 0x08) k |= B(PAD_B);
    if (d[3] & 0x40) k |= B(PAD_RB);
    if (d[3] & 0x80) k |= B(PAD_RT);
    if (d[4] & 0x01) k |= B(PAD_BACK);
    if (d[4] & 0x02) k |= B(PAD_START);
    if (d[4] & 0x04) k |= B(PAD_RS);
    if (d[4] & 0x08) k |= B(PAD_LS);
    if (d[4] & 0x10) k |= B(PAD_GUIDE);
    if (d[4] & 0x20) k |= B(PAD_MISC);
    if (d[5] & 0x01) k |= B(PAD_DOWN);
    if (d[5] & 0x02) k |= B(PAD_UP);
    if (d[5] & 0x04) k |= B(PAD_RIGHT);
    if (d[5] & 0x08) k |= B(PAD_LEFT);
    if (d[5] & 0x40) k |= B(PAD_LB);
    if (d[5] & 0x80) k |= B(PAD_LT);
    s->axis[PAD_AX_LX] = sw_axis(d[6] | (d[7] & 0xf) << 8, 0);
    s->axis[PAD_AX_LY] = sw_axis(d[7] >> 4 | d[8] << 4, 1);
    s->axis[PAD_AX_RX] = sw_axis(d[9] | (d[10] & 0xf) << 8, 0);
    s->axis[PAD_AX_RY] = sw_axis(d[10] >> 4 | d[11] << 4, 1);
    s->axis[PAD_AX_LT] = (k & B(PAD_LT)) ? 32767 : 0;
    s->axis[PAD_AX_RT] = (k & B(PAD_RT)) ? 32767 : 0;
    s->buttons = k;
    return 1;
}

static int dec_generic(struct pad *p, const uint8_t *d, unsigned n, struct pad_state *s)
{
    if (p->map.uses_ids && n) {
        int known = 0;
        for (int i = 0; i < p->map.nfields; i++) if (p->map.f[i].report_id == d[0]) known = 1;
        if (!known) return 0;
    }
    hid_decode_pad(&p->map, d, n, s);
    if (!p->analog_triggers) {
        s->axis[PAD_AX_LT] = (s->buttons & B(PAD_LT)) ? 32767 : 0;
        s->axis[PAD_AX_RT] = (s->buttons & B(PAD_RT)) ? 32767 : 0;
    }
    return 1;
}

extern void input_note_pad(int pad_kind) __attribute__((weak));   // usbhid.c; a host test may provide its own
extern uint32_t guide_ov_pad(int slot, uint32_t buttons) __attribute__((weak));   // guide_ov.c; host tests go without
extern uint32_t osk_ov_pad(int slot, uint32_t buttons, int16_t *axes, int naxes) __attribute__((weak));   // osk_ov.c (the OS keyboard)
extern void inputhint_note(int device, int pad_kind, int swapped) __attribute__((weak));   // HNT1 (inputhint.c)
static uint32_t swap_face(uint32_t b)
{
    uint32_t m = B(PAD_A) | B(PAD_B) | B(PAD_X) | B(PAD_Y);
    return (b & ~m) | ((b & B(PAD_A)) ? B(PAD_B) : 0) | ((b & B(PAD_B)) ? B(PAD_A) : 0)
         | ((b & B(PAD_X)) ? B(PAD_Y) : 0) | ((b & B(PAD_Y)) ? B(PAD_X) : 0);
}
void gamepad_report(int slot, const uint8_t *d, unsigned n)
{
    USB_GUARD;
    if (slot < 0 || slot >= PAD_MAX || !pads[slot].kind || pads[slot].muted) return;
    struct pad *p = &pads[slot];
    struct pad_state s = p->st;
    // decoders that keep some bits (GIP's Guide report) start from the pad's own order
    if (p->swap) s.buttons = swap_face(s.buttons);
    int ok = 0;
    switch (p->kind) {
    case PAD_KIND_XBOX360: ok = dec_360(p, d, n, &s); break;
    case PAD_KIND_XBOXONE: ok = dec_gip(p, d, n, &s); break;
    case PAD_KIND_PS4:     ok = dec_ps4(p, d, n, &s); break;
    case PAD_KIND_PS5:     ok = dec_ps5(p, d, n, &s); break;
    case PAD_KIND_SWITCH:  ok = dec_switch(p, d, n, &s); break;
    default:               ok = dec_generic(p, d, n, &s); break;
    }
    if (!ok) return;
    // The device's button layout (Devices tab): Nintendo puts A on the right.
    // Every consumer (apps, the overlay, player routing) sees the swapped bits.
    p->swap = inputdev_pad_swap(slot, p->kind);
    if (p->swap) s.buttons = swap_face(s.buttons);
    // (agent E) a real pad (USB or Bluetooth; virtual pads don't come here) was
    // used: a new press, or a stick crossing the deadzone (noise never does)
    int used = (s.buttons & ~p->st.buttons) != 0;
    for (int a = 0; a < PAD_NAXES && !used; a++) {
        int o = p->st.axis[a] < 0 ? -p->st.axis[a] : p->st.axis[a], v = s.axis[a] < 0 ? -s.axis[a] : s.axis[a];
        if (v > 16000 && o <= 16000) used = 1;
    }
#ifndef HOST                                  // (host tests link gamepad.c without usbhid.c)
    if (used) input_note_physical();
#endif
    // The device used last, for button hints (input_last_device). Here, on
    // the one path every real pad's reports take, so a Bluetooth pad counts
    // exactly as a USB one does.
    if (used) last_swap = p->swap;
    if (used && input_note_pad) input_note_pad(p->kind);
    if (used && inputhint_note) inputhint_note(2 /* PIN_HINT_DEV_PAD */, p->kind, p->swap);
    commit(slot, &s);
#ifndef HOST
    // A single DS4 report can contain stick/button changes and mouse motion.
    // Commit pad history first so its touch-mouse activity is the final modality.
    if (p->kind == PAD_KIND_PS4) gamepad_touch_hook(slot, d, n);
#endif
}

// The decoded state s becomes the pad's state: events for what changed
// (USB reports and virtual pads alike).
static void commit(int slot, struct pad_state *sp)
{
    struct pad *p = &pads[slot];
    struct pad_state s = *sp;
    // Analogue triggers also act as digital LT/RT past half travel.
    if (p->kind != PAD_KIND_SWITCH) {
        if (s.axis[PAD_AX_LT] > 16384) s.buttons |= B(PAD_LT); else if (p->kind != PAD_KIND_GENERIC || p->analog_triggers) s.buttons &= ~B(PAD_LT);
        if (s.axis[PAD_AX_RT] > 16384) s.buttons |= B(PAD_RT); else if (p->kind != PAD_KIND_GENERIC || p->analog_triggers) s.buttons &= ~B(PAD_RT);
    }
    // A pinned guide's Select combos (guide_ov.c) never reach apps.
    if (guide_ov_pad) s.buttons = guide_ov_pad(slot, s.buttons);
    // The on-screen keyboard, while it is up, takes every button but Guide and the sticks.
    if (osk_ov_pad) s.buttons = osk_ov_pad(slot, s.buttons, s.axis, PAD_NAXES);
    uint32_t ch = s.buttons ^ p->st.buttons;
    for (int b = 0; b < PAD_NBUTTONS; b++) {
        if (!(ch & B(b))) continue;
        int down = (s.buttons & B(b)) != 0;
        if (b == PAD_GUIDE) { if (down) guide_count++; continue; }   // OS key, never an app event
        emit(PADEV_BUTTON, slot, b, down);
    }
    for (int a = 0; a < PAD_NAXES; a++) {
        int o = p->st.axis[a], v = s.axis[a], dlt = v > o ? v - o : o - v;
        // Raw sticks jitter by a few LSBs: only report real moves (and rests).
        if (dlt >= 128 || (v != o && (v == 0 || v >= 32767 || v <= -32768)))
            emit(PADEV_AXIS, slot, a, v);
        else
            s.axis[a] = (int16_t)o;                      // keep the reported value
    }
    inputdev_pad(slot,s.buttons,s.axis,p->kind,p->source);
    p->st.buttons = s.buttons;
    for (int a = 0; a < PAD_NAXES; a++) p->st.axis[a] = s.axis[a];
}

// Guide held on any pad now (homekey.c: hold Guide = dashboard).
int gamepad_guide_down(void)
{
    USB_GUARD;
    for (int s = 0; s < PAD_MAX; s++)
        if (pads[s].kind && (pads[s].st.buttons & B(PAD_GUIDE))) return 1;
    return 0;
}

int gamepad_guide_taken(void)
{
    USB_GUARD;
    int n = guide_count;
    guide_count = 0;
    return n;
}

// Left stick -> arrows, with hysteresis (on past 16000, off inside 8000) and
// only after the stick has been seen centred once: a drifting or mis-decoded
// stick must never hold an arrow, because a held arrow swallows the press
// edges of every other device (the dashboard sees one OR-ed key state).
static unsigned stick_arrows(struct pad *p)
{
    int x = p->st.axis[PAD_AX_LX], y = p->st.axis[PAD_AX_LY];
    int ax_ = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (!p->stick_ok) {
        if (ax_ < 8000 && ay < 8000) p->stick_ok = 1;
        return 0;
    }
    unsigned k = p->stick_keys;
    if (ay < 8000) k &= ~(unsigned)(K_UP | K_DOWN);
    else if (ay > 16000) k = (k & ~(unsigned)(K_UP | K_DOWN)) | (y < 0 ? K_UP : K_DOWN);
    if (ax_ < 8000) k &= ~(unsigned)(K_LEFT | K_RIGHT);
    else if (ax_ > 16000) k = (k & ~(unsigned)(K_LEFT | K_RIGHT)) | (x < 0 ? K_LEFT : K_RIGHT);
    p->stick_keys = k;
    return k;
}

// Triggers -> page up / down. Analog triggers: on past 60 %, off below 30 %
// (a resting or half-pressed trigger must not chatter); digital ones (some
// HID pads) use their LT / RT button bits.
static unsigned trig_keys(struct pad *p)
{
    unsigned k = p->trig_keys;
    int analog = p->kind != PAD_KIND_GENERIC || p->analog_triggers;
    for (int t = 0; t < 2; t++) {
        unsigned bit = t ? K_PAGE_DOWN : K_PAGE_UP;
        if (analog) {
            int a = p->st.axis[t ? PAD_AX_RT : PAD_AX_LT];
            if (a > 19660) k |= bit;
            else if (a < 9830) k &= ~bit;
        } else {
            if (p->st.buttons & B(t ? PAD_RT : PAD_LT)) k |= bit; else k &= ~bit;
        }
    }
    if ((k & (K_PAGE_UP | K_PAGE_DOWN)) == (K_PAGE_UP | K_PAGE_DOWN)) k = 0;   // both: neither
    p->trig_keys = k;
    return k;
}

unsigned gamepad_keys(void)
{
    USB_GUARD;
    unsigned k = 0;
    for (int i = 0; i < PAD_MAX; i++) {
        if (!pads[i].kind) continue;
        uint32_t b = pads[i].st.buttons;
        unsigned d = stick_arrows(&pads[i]);
        if (b & B(PAD_UP))    d |= K_UP;
        if (b & B(PAD_DOWN))  d |= K_DOWN;
        if (b & B(PAD_LEFT))  d |= K_LEFT;
        if (b & B(PAD_RIGHT)) d |= K_RIGHT;
        if ((d & (K_UP | K_DOWN)) == (K_UP | K_DOWN)) d &= ~(unsigned)(K_UP | K_DOWN);        // never both
        if ((d & (K_LEFT | K_RIGHT)) == (K_LEFT | K_RIGHT)) d &= ~(unsigned)(K_LEFT | K_RIGHT);
        k |= d;
        if (b & (B(PAD_A) | B(PAD_START))) k |= K_USE;
        if (b & B(PAD_B)) k |= K_ESC;
        if (b & B(PAD_BACK)) k |= K_MENU;
        if (b & B(PAD_LB)) k |= K_TAB_PREV;                 // bumpers: previous / next tab
        if (b & B(PAD_RB)) k |= K_TAB_NEXT;
        if (b & B(PAD_Y)) k |= K_NORTH;                     // the mini-dash's Dashboard shortcut
        k |= trig_keys(&pads[i]);                           // triggers: page up / down
    }
    return k;
}

// Keyboard keys `kb` OR-ed with the pads' keys, with press edges kept per
// device: a bit newly pressed on one side while the other already holds it
// is cleared for this call, so the caller (which only sees the OR) still
// gets a release -> press edge on the next call.
unsigned gamepad_merge_keys(unsigned kb)
{
    USB_GUARD;
    static unsigned prev_kb, prev_pk;
    unsigned pk = gamepad_keys();
    unsigned fresh = (kb & ~prev_kb & prev_pk) | (pk & ~prev_pk & prev_kb);
    prev_kb = kb; prev_pk = pk;
    return (kb | pk) & ~fresh;
}

// ------------------------------------------- HID report descriptor parser --
static uint32_t ival(const uint8_t *p, int sz) { uint32_t v = 0; for (int i = 0; i < sz; i++) v |= (uint32_t)p[i] << (8 * i); return v; }
static int32_t sval(const uint8_t *p, int sz)
{
    uint32_t v = ival(p, sz);
    if (sz == 1) return (int8_t)v;
    if (sz == 2) return (int16_t)v;
    return (int32_t)v;
}

// Generic-button order -> standard button (the common "XInput-like" DirectInput order).
static const uint8_t gen_buttons[13] = {
    PAD_A, PAD_B, PAD_X, PAD_Y, PAD_LB, PAD_RB, PAD_LT, PAD_RT, PAD_BACK, PAD_START, PAD_LS, PAD_RS, PAD_GUIDE };

int gamepad_hid_is_pad(const uint8_t *rd, unsigned len)
{
    USB_GUARD;
    struct hid_map m;
    return hid_parse_pad(rd, len, &m) > 0;
}

int hid_parse_pad(const uint8_t *rd, unsigned len, struct hid_map *m)
{
    struct glob { uint16_t page; int32_t lmin, lmax; uint32_t rsize, rcount; uint8_t rid; } g = { 0 }, stack[4];
    int sp = 0;
    uint32_t usages[16]; int nus = 0;
    uint32_t umin = 0, umax = 0; int have_range = 0;
    uint16_t bitpos[256] = { 0 };
    int depth = 0, in_pad = 0, pad_depth = -1;
    int have[6] = { 0 };
    m->nfields = 0; m->uses_ids = 0;
    for (unsigned i = 0; i < len;) {
        uint8_t b = rd[i];
        if (b == 0xFE) { if (i + 1 >= len) break; i += 3 + rd[i + 1]; continue; }   // long item
        int sz = b & 3; if (sz == 3) sz = 4;
        if (i + 1 + sz > len) break;
        const uint8_t *dp = rd + i + 1;
        int type = (b >> 2) & 3, tag = b >> 4;
        uint32_t u = ival(dp, sz);
        if (type == 1) {                                    // global
            switch (tag) {
            case 0: g.page = (uint16_t)u; break;
            case 1: g.lmin = sval(dp, sz); break;
            case 2: g.lmax = sz < 4 && g.lmin >= 0 ? (int32_t)u : sval(dp, sz); break;
            case 7: g.rsize = u; break;
            case 8: g.rid = (uint8_t)u; m->uses_ids = 1; break;
            case 9: g.rcount = u; break;
            case 10: if (sp < 4) stack[sp++] = g; break;
            case 11: if (sp) g = stack[--sp]; break;
            }
        } else if (type == 2) {                             // local
            if (sz < 4) u |= (uint32_t)g.page << 16;
            if (tag == 0 && nus < 16) usages[nus++] = u;
            else if (tag == 1) { umin = u; have_range = 1; }
            else if (tag == 2) { umax = u; have_range = 1; }
        } else if (type == 0) {                             // main
            if (tag == 10) {                                // collection
                uint32_t cu = nus ? usages[0] : 0;
                if (u == 1 && !in_pad && (cu == 0x10004 || cu == 0x10005 || cu == 0x10008)) { in_pad = 1; pad_depth = depth; }
                depth++;
            } else if (tag == 12) {                         // end collection
                depth--;
                if (in_pad && depth == pad_depth) in_pad = 0;
            } else if (tag == 8) {                          // input
                int is_const = u & 1, is_var = (u >> 1) & 1;
                for (uint32_t k = 0; k < g.rcount; k++) {
                    uint32_t us = 0;
                    if (have_range) us = umin + k <= umax ? umin + k : umax;
                    else if (nus) us = usages[k < (uint32_t)nus ? k : (uint32_t)nus - 1];
                    uint16_t pg = (uint16_t)(us >> 16), id = (uint16_t)us;
                    if (in_pad && !is_const && is_var && m->nfields < HIDF_MAX && g.rsize && g.rsize <= 32) {
                        struct hid_field f = { g.rid, bitpos[g.rid], (uint16_t)g.rsize, pg, id, g.lmin, g.lmax, GF_NONE, 0 };
                        if (pg == 9 && id >= 1 && id <= 13) { f.role = GF_BUTTON; f.index = gen_buttons[id - 1]; }
                        else if (pg == 1 && id >= 0x30 && id <= 0x35) { f.role = GF_AXIS; f.index = (uint8_t)(id - 0x30); have[id - 0x30] = 1; }
                        else if (pg == 1 && id == 0x39) f.role = GF_HAT;
                        else if (pg == 2 && id == 0xC4) { f.role = GF_TRIGGER; f.index = PAD_AX_RT; }
                        else if (pg == 2 && id == 0xC5) { f.role = GF_TRIGGER; f.index = PAD_AX_LT; }
                        else if (pg == 0x0C && id == 0x223) { f.role = GF_BUTTON; f.index = PAD_GUIDE; }
                        if (f.role != GF_NONE) m->f[m->nfields++] = f;
                    }
                    bitpos[g.rid] = (uint16_t)(bitpos[g.rid] + g.rsize);
                }
            }
            nus = 0; have_range = 0; umin = umax = 0;     // locals end at a main item
        }
        i += 1 + sz;
    }
    // Axes: X,Y = left stick. Rx,Ry present -> right stick, Z/Rz -> triggers;
    // otherwise Z,Rz = right stick (most DirectInput pads).
    int rxry = have[3] && have[4];
    for (int i = 0; i < m->nfields; i++) {
        struct hid_field *f = &m->f[i];
        if (f->role != GF_AXIS) continue;
        switch (f->index) {
        case 0: f->index = PAD_AX_LX; break;
        case 1: f->index = PAD_AX_LY; break;
        case 2: if (rxry) { f->role = GF_TRIGGER; f->index = PAD_AX_LT; } else f->index = PAD_AX_RX; break;
        case 3: f->index = PAD_AX_RX; break;
        case 4: f->index = PAD_AX_RY; break;
        case 5: if (rxry) { f->role = GF_TRIGGER; f->index = PAD_AX_RT; } else f->index = PAD_AX_RY; break;
        }
    }
    int sticks = 0, buttons = 0;
    for (int i = 0; i < m->nfields; i++) {
        if (m->f[i].role == GF_AXIS || m->f[i].role == GF_HAT) sticks++;
        if (m->f[i].role == GF_BUTTON) buttons++;
    }
    if (!sticks && !buttons) m->nfields = 0;
    return m->nfields;
}

static uint32_t getbits(const uint8_t *r, unsigned len, unsigned bit, unsigned n)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned b = bit + i;
        if (b / 8 >= len) break;
        v |= (uint32_t)((r[b / 8] >> (b % 8)) & 1) << i;
    }
    return v;
}

void hid_decode_pad(const struct hid_map *m, const uint8_t *r, unsigned len, struct pad_state *s)
{
    uint8_t id = 0;
    if (m->uses_ids) { if (!len) return; id = r[0]; r++; len--; }
    uint32_t k = 0, touched = 0;
    for (int i = 0; i < m->nfields; i++) {
        const struct hid_field *f = &m->f[i];
        if (f->report_id != id) continue;
        uint32_t raw = getbits(r, len, f->bit, f->size);
        int32_t v = (int32_t)raw;
        if (f->lmin < 0 && f->size < 32 && (raw >> (f->size - 1)) & 1) v = (int32_t)(raw | (~0u << f->size));
        int64_t span = (int64_t)f->lmax - f->lmin;
        switch (f->role) {
        case GF_BUTTON: touched |= B(f->index); if (v) k |= B(f->index); break;
        case GF_HAT: {
            touched |= B(PAD_UP) | B(PAD_DOWN) | B(PAD_LEFT) | B(PAD_RIGHT);
            int h = v - f->lmin;
            if (span >= 7 && v >= f->lmin && v <= f->lmax) k |= hat_bits(span == 3 ? h * 2 : h);
            else if (span == 3 && v >= f->lmin && v <= f->lmax) k |= hat_bits(h * 2);
            break;
        }
        case GF_AXIS: case GF_TRIGGER: {
            if (span <= 0) break;
            if (v < f->lmin) v = f->lmin;
            if (v > f->lmax) v = f->lmax;
            int64_t n = ((int64_t)(v - f->lmin) * 65535) / span - 32768;   // -32768..32767
            if (f->role == GF_TRIGGER) n = (n + 32768) / 2;
            s->axis[f->index] = (int16_t)n;
            break;
        }
        }
    }
    s->buttons = (s->buttons & ~touched) | k;
}

int gamepad_set_active(int slot,int on)
{
    USB_GUARD;if(slot<0||slot>=PAD_MAX||!pads[slot].kind)return -1;
    struct pad_state state=pads[slot].st;state.buttons=0;memset(state.axis,0,sizeof state.axis);commit(slot,&state);
    pads[slot].muted=!on;
#if !defined(HOST) || defined(INPUTDEV_HOST_HOOKS)
    struct input_device d;uint32_t id=inputdev_pad_id(slot);
    if(!inputdev_get(id,&d)){if(on)inputdev_connect(d.key,d.kind,d.source,d.backend,d.vid,d.pid,d.name,d.player);else inputdev_enable(id,0);}
#endif
    return 0;
}

// The button layout a pad's hints should show (sysui_glyph): swapped A/B, X/Y.
int gamepad_swapped(int slot) { USB_GUARD; return slot >= 0 && slot < PAD_MAX && pads[slot].kind && pads[slot].swap; }
int gamepad_last_swapped(void) { USB_GUARD; return last_swap; }
