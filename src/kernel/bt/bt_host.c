// bt_host.c - Classic HID host core (see bt_host.h). GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_host.h"
#include "bt_h4.h"

// HCI commands used here (OGF << 10 | OCF)
#define OP_INQUIRY          0x0401
#define OP_CREATE_CONN      0x0405
#define OP_DISCONNECT       0x0406
#define OP_ACCEPT_CONN      0x0409
#define OP_LINK_KEY_REPLY   0x040B
#define OP_LINK_KEY_NEG     0x040C
#define OP_PIN_REPLY        0x040D
#define OP_PIN_NEG          0x040E
#define OP_AUTH_REQ         0x0411
#define OP_SET_ENCRYPT      0x0413
#define OP_IO_CAP_REPLY     0x042B
#define OP_USER_CONFIRM     0x042C
#define OP_SET_EVENT_MASK   0x0C01
#define OP_WRITE_SCAN       0x0C1A
#define OP_WRITE_COD        0x0C24
#define OP_WRITE_SSP        0x0C56
#define OP_WRITE_INQ_MODE   0x0C45
#define OP_READ_BUF_SIZE    0x1005

static void say(struct bt_host *b, const char *fmt, const uint8_t *a, int v)
{
    if (!b->sink.log) return;
    char m[96];
    // addresses are logged by their last two bytes only
    if (a) snprintf(m, sizeof m, fmt, a[1], a[0], v);
    else snprintf(m, sizeof m, fmt, v);
    b->sink.log(b->sink.ctx, m);
}

static struct bt_dev *by_addr(struct bt_host *b, const uint8_t *a)
{
    for (int i = 0; i < BT_MAX_DEV; i++) if (b->dev[i].state != BD_FREE && !memcmp(b->dev[i].addr, a, 6)) return &b->dev[i];
    return 0;
}
static struct bt_dev *by_acl(struct bt_host *b, uint16_t acl)
{
    for (int i = 0; i < BT_MAX_DEV; i++)
        if (b->dev[i].state != BD_FREE && b->dev[i].state != BD_CONNECTING && b->dev[i].acl == acl) return &b->dev[i];
    return 0;
}
static struct bt_dev *new_dev(struct bt_host *b, const uint8_t *a)
{
    for (int i = 0; i < BT_MAX_DEV; i++)
        if (b->dev[i].state == BD_FREE) {
            struct bt_dev *d = &b->dev[i];
            memset(d, 0, sizeof *d);
            memcpy(d->addr, a, 6);
            d->state = BD_CONNECTING;
            return d;
        }
    return 0;
}
static int idx(struct bt_host *b, struct bt_dev *d) { return (int)(d - b->dev); }
struct bt_dev *bth_by_addr(struct bt_host *b, const uint8_t *a) { return by_addr(b, a); }
struct bt_dev *bth_new_dev(struct bt_host *b, const uint8_t *a) { return new_dev(b, a); }
void bth_say(struct bt_host *b, const char *fmt, const uint8_t *a, int v) { say(b, fmt, a, v); }

static void cmd(struct bt_host *b, uint16_t op, const void *p, uint8_t n) { hci_cmd(b->hci, op, p, n, 0, 0); }
static void cmd_addr(struct bt_host *b, uint16_t op, const uint8_t *a) { cmd(b, op, a, 6); }

// ---- L2CAP glue --------------------------------------------------------
static int l2_out(void *ctx, uint16_t acl, const uint8_t *f, size_t n)
{
    struct bt_host *b = ctx;
    uint8_t pkt[5 + L2_MTU + 16];
    if (b->acl_credits <= 0) return -1;              // the controller's buffers are full: the caller retries
    size_t k = h4_acl(pkt, sizeof pkt, acl, 2, f, (uint16_t)n);
    if (!k || b->acl_out(b->acl_ctx, pkt, k)) return -1;
    b->acl_credits--;
    return 0;
}

static void sdp_send(struct bt_host *b, struct bt_dev *d, const uint8_t *q, size_t n) { l2_send(&b->l2, d->sdp, q, n); }

static void hid_ready(struct bt_host *b, struct bt_dev *d)
{
    if (d->state == BD_UP || d->closing || d->state == BD_AUTH || d->state == BD_ENCRYPT || !d->ctrl || !d->intr || d->ctrl->state != L2_OPEN || d->intr->state != L2_OPEN || d->sdp_phase < 2) return;
    d->state = BD_UP;
    say(b, "bt: ..%02x:%02x HID up (%d)", d->addr, (int)d->dlen);
    if (b->sink.hid_up) b->sink.hid_up(b->sink.ctx, idx(b, d), d->vid, d->pid, d->desc, d->dlen);
}

static void sdp_next(struct bt_host *b, struct bt_dev *d)
{
    uint8_t q[64];
    size_t n = 0;
    if (d->sdp_phase == 0) n = sdp_start(&b->sdp, SDP_UUID_HID, 0x0000, 0xFFFF, q, sizeof q);
    else if (d->sdp_phase == 1) n = sdp_start(&b->sdp, SDP_UUID_PNP, 0x0200, 0x0205, q, sizeof q);
    if (n) sdp_send(b, d, q, n);
}

// A reconnecting device may already have opened one channel. Reuse any
// pending or open channel, rather than racing it with a duplicate request.
static void drive_hid(struct bt_host *b, struct bt_dev *d)
{
    if (d->closing || !d->drive_setup || d->sdp_phase < 2) return;
    d->state = BD_HID;
    if (!d->ctrl) {
        d->ctrl = l2_find_psm(&b->l2,d->acl,L2_PSM_HID_CTRL);
        if (!d->ctrl) d->ctrl = l2_connect(&b->l2,d->acl,L2_PSM_HID_CTRL);
    }
    if (d->ctrl && d->ctrl->state == L2_OPEN && !d->intr) {
        d->intr = l2_find_psm(&b->l2,d->acl,L2_PSM_HID_INTR);
        if (!d->intr) d->intr = l2_connect(&b->l2,d->acl,L2_PSM_HID_INTR);
    }
    hid_ready(b,d);
}

static void start_auth(struct bt_host *b, struct bt_dev *d)
{
    d->drive_setup = 1;
    d->state = BD_AUTH;
    uint8_t h[2] = { (uint8_t)d->acl, (uint8_t)(d->acl >> 8) };
    cmd(b, OP_AUTH_REQ, h, 2);
}

static void start_sdp(struct bt_host *b, struct bt_dev *d)
{
    if (d->closing) return;
    d->state = BD_SDP;
    if (!d->sdp) d->sdp = l2_connect(&b->l2, d->acl, L2_PSM_SDP);
}

static void sdp_result(struct bt_host *b, struct bt_dev *d)
{
    const uint8_t *el, *desc; size_t elen, dl; uint32_t v;
    if (d->sdp_phase == 0) {
        if (sdp_find_attr(b->sdp.acc, b->sdp.acc_n, SDP_ATTR_HID_DESC, &el, &elen) == 0 &&
            sdp_hid_descriptor(el, elen, &desc, &dl) == 0 && dl <= sizeof d->desc) {
            memcpy(d->desc, desc, dl); d->dlen = dl;
        }
    } else {
        if (sdp_find_attr(b->sdp.acc, b->sdp.acc_n, SDP_ATTR_VENDOR, &el, &elen) == 0 && sde_uint(el, elen, &v) == 0) d->vid = (uint16_t)v;
        if (sdp_find_attr(b->sdp.acc, b->sdp.acc_n, SDP_ATTR_PRODUCT, &el, &elen) == 0 && sde_uint(el, elen, &v) == 0) d->pid = (uint16_t)v;
    }
    d->sdp_phase++;
    if (d->sdp_phase < 2) { sdp_next(b, d); return; }
    l2_disconnect(&b->l2, d->sdp);
    d->sdp = 0;
    if (d->drive_setup) drive_hid(b, d);
    hid_ready(b, d);
}

// We publish no records: every query gets an empty answer rather than
// silence (a device waiting on its query hangs up after ~20 s).
static void sdp_serve(struct bt_host *b, struct l2_ch *c, const uint8_t *p, size_t n)
{
    if (n < 5) return;
    uint8_t r[10] = { 0, p[1], p[2], 0, 0 };
    size_t rn;
    if (p[0] == 0x02) { r[0] = 0x03; r[4] = 5; rn = 10; }                          // search: 0 of 0 records
    else if (p[0] == 0x06) { r[0] = 0x07; r[4] = 5; r[6] = 2; r[7] = 0x35; rn = 10; }   // search+attributes: seq {}
    else { r[0] = 0x01; r[4] = 2; r[6] = p[0] == 0x04 ? 0x02 : 0x03; rn = 7; }     // error: bad handle / bad syntax
    l2_send(&b->l2, c, r, rn);
    say(b, "bt: answered a device SDP query (pdu %02x)", 0, p[0]);
}

// A device that never answers our SDP queries: carry on to HID without
// its records (no descriptor, no VID/PID) rather than stall until it hangs up.
static void sdp_give_up(struct bt_host *b, struct bt_dev *d)
{
    say(b, "bt: ..%02x:%02x SDP gave no answer (phase %d): HID without it", d->addr, d->sdp_phase);
    struct l2_ch *c = d->sdp;
    d->sdp = 0; d->sdp_since = 0;
    if (c) l2_disconnect(&b->l2, c);
    d->sdp_phase = 2;
    if (d->drive_setup) drive_hid(b, d);
    hid_ready(b, d);
}

static void l2_opened(void *ctx, struct l2_ch *c)
{
    struct bt_host *b = ctx;
    struct bt_dev *d = by_acl(b, c->acl);
    if (!d || d->closing) return;
    if (c->psm == L2_PSM_SDP) {
        // Ours: start the queries. Else the device browsing our records (a
        // Switch Pro clone does): sdp_serve answers it, our client goes on.
        if (c == d->sdp) { d->sdp_phase = 0; sdp_next(b, d); }
        return;
    }
    if (c->psm == L2_PSM_HID_CTRL) {
        d->ctrl = c;
        if (d->drive_setup && d->sdp_phase >= 2) drive_hid(b,d);
    }
    if (c->psm == L2_PSM_HID_INTR) d->intr = c;
    // a pad that reconnected on its own: read its records now
    if (!d->drive_setup && d->ctrl && d->intr && d->sdp_phase < 2 && !d->sdp) d->sdp = l2_connect(&b->l2, d->acl, L2_PSM_SDP);
    hid_ready(b, d);
}

static void l2_closed(void *ctx, struct l2_ch *c, int reason)
{
    (void)reason;
    struct bt_host *b = ctx;
    struct bt_dev *d = by_acl(b, c->acl);
    if (!d) return;
    if (c == d->sdp) d->sdp = 0;
    if (c == d->ctrl || c == d->intr) {
        if (c == d->ctrl) d->ctrl = 0; else d->intr = 0;
        if (d->state == BD_UP) {
            d->state = BD_HID;
            if (b->sink.hid_down) b->sink.hid_down(b->sink.ctx, idx(b, d));
        }
    }
}

static void l2_data(void *ctx, struct l2_ch *c, const uint8_t *p, size_t n)
{
    struct bt_host *b = ctx;
    struct bt_dev *d = by_acl(b, c->acl);
    if (!d) return;
    if (c->psm == L2_PSM_SDP && c != d->sdp) { sdp_serve(b, c, p, n); return; }
    if (c == d->sdp) {
        uint8_t q[64]; size_t qn;
        int r = sdp_on_pdu(&b->sdp, p, n, q, sizeof q, &qn);
        if (r == 0 && qn) sdp_send(b, d, q, qn);
        else if (r == 1) sdp_result(b, d);
        else if (r < 0) { d->sdp_phase++; if (d->sdp_phase < 2) sdp_next(b, d); else sdp_result(b, d); }
        return;
    }
    if (c == d->intr && d->state == BD_UP && b->sink.hid_input) b->sink.hid_input(b->sink.ctx, idx(b, d), p, n);
}

static int l2_accept(void *ctx, uint16_t acl, uint16_t psm)
{
    struct bt_host *b = ctx;
    struct bt_dev *d = by_acl(b, acl);
    // A second SDP channel is the device's own client (ours runs beside it).
    return d && !d->closing && (psm == L2_PSM_SDP || !l2_find_psm(&b->l2,acl,psm)) &&
           (psm == L2_PSM_HID_CTRL || psm == L2_PSM_HID_INTR || psm == L2_PSM_SDP);
}

// ---- public -----------------------------------------------------------
void bt_host_init(struct bt_host *b, struct hci *hci, const struct bt_sink *s,
                  int (*acl_out)(void *, const uint8_t *, size_t), void *acl_ctx)
{
    memset(b, 0, sizeof *b);
    b->hci = hci; b->sink = *s; b->acl_out = acl_out; b->acl_ctx = acl_ctx;
    struct l2_io io = { l2_out, l2_opened, l2_closed, l2_data, l2_accept, b };
    l2_init(&b->l2, &io);
    b->acl_credits = 1;
}

static void buf_size_done(void *ctx, uint16_t op, int st, const uint8_t *r, size_t n)
{
    (void)op;
    struct bt_host *b = ctx;
    if (!st && n >= 7) { b->acl_max = r[3] | r[4] << 8; b->acl_credits = b->acl_max; }
}

static void addr_done(void *ctx, uint16_t op, int st, const uint8_t *r, size_t n)
{
    (void)op;
    struct bt_host *b = ctx;
    if (!st && n >= 6) memcpy(b->le_addr, r, 6);
}

void bt_host_start(struct bt_host *b)
{
    hci_cmd(b->hci, OP_READ_BUF_SIZE, 0, 0, buf_size_done, b);
    static const uint8_t mask[8] = { 0xFF, 0xFF, 0xFB, 0xFF, 0x07, 0xF8, 0xBF, 0x3D };   // the usual Classic set
    cmd(b, OP_SET_EVENT_MASK, mask, 8);
    uint8_t one = 1, ext = 2;
    cmd(b, OP_WRITE_SSP, &one, 1);
    cmd(b, OP_WRITE_INQ_MODE, &ext, 1);                // extended inquiry results (names)
    static const uint8_t cod[3] = { 0x00, 0x01, 0x00 };   // major class "computer" (no console class exists)
    cmd(b, OP_WRITE_COD, cod, 3);
    uint8_t scan = 0x02;                                // page scan: paired devices can reconnect
    cmd(b, OP_WRITE_SCAN, &scan, 1);
    hci_cmd(b->hci, 0x1009, 0, 0, addr_done, b);        // our address, for LE pairing's c1
    ble_start(b);
}

void bt_host_scan(struct bt_host *b, int seconds)
{
    int len = seconds * 100 / 128;                      // units of 1.28 s
    if (len < 1) len = 1;
    if (len > 0x30) len = 0x30;
    uint8_t p[5] = { 0x33, 0x8B, 0x9E, (uint8_t)len, 0 };   // GIAC, unlimited responses
    cmd(b, OP_INQUIRY, p, 5);
    ble_scan(b, 1);                                     // LE HID devices (keyboards, remotes) only advertise
    b->pairing = 1;
    b->scanning = 1;
}

int bt_host_connect(struct bt_host *b, const uint8_t addr[6])
{
    if (by_addr(b, addr)) return -1;
    struct bt_dev *d = new_dev(b, addr);
    if (!d) return -1;
    d->outgoing = 1; d->drive_setup = 1;
    uint8_t p[13];
    memcpy(p, addr, 6);
    p[6] = 0x18; p[7] = 0xCC;                           // DM1 DH1 DM3 DH3 DM5 DH5
    p[8] = 0x01; p[9] = 0; p[10] = 0; p[11] = 0;        // page scan R1, clock offset unknown
    p[12] = 0x01;                                        // allow role switch
    cmd(b, OP_CREATE_CONN, p, 13);
    say(b, "bt: connecting to ..%02x:%02x%.0d", addr, 0);
    return idx(b, d);
}

void bt_host_disconnect(struct bt_host *b, int i)
{
    if (i < 0 || i >= BT_MAX_DEV || b->dev[i].state == BD_FREE) return;
    if (ble_cancel(b, &b->dev[i])) return;
    if(b->dev[i].state==BD_CONNECTING){cmd_addr(b,0x0408,b->dev[i].addr);b->dev[i].state=BD_FREE;return;}
    if (b->dev[i].closing) return;
    b->dev[i].closing = 1;
    uint8_t p[3] = { (uint8_t)b->dev[i].acl, (uint8_t)(b->dev[i].acl >> 8), 0x13 };   // remote user terminated
    cmd(b, OP_DISCONNECT, p, 3);
}

int bt_host_hid_send(struct bt_host *b, int i, int intr, const uint8_t *p, size_t n)
{
    if (i < 0 || i >= BT_MAX_DEV || b->dev[i].state != BD_UP || b->dev[i].le) return -1;
    return l2_send(&b->l2, intr ? b->dev[i].intr : b->dev[i].ctrl, p, n);
}

void bt_host_acl(struct bt_host *b, const uint8_t *pkt, size_t n)
{
    if (n < 4) return;
    uint16_t hf = (uint16_t)(pkt[0] | pkt[1] << 8), len = (uint16_t)(pkt[2] | pkt[3] << 8);
    if ((size_t)len + 4 > n) return;
    struct bt_dev *d = by_acl(b, hf & 0x0FFF);
    if (d && d->le) { if (((hf >> 12) & 3) != 1) ble_acl(b, d, pkt + 4, len); return; }
    l2_on_acl(&b->l2, hf, pkt + 4, len);
}

static void link_gone(struct bt_host *b, struct bt_dev *d)
{
    l2_link_down(&b->l2, d->acl);                       // closing the HID channels reports hid_down once
    if (d->state == BD_UP && b->sink.hid_down) b->sink.hid_down(b->sink.ctx, idx(b, d));
    d->state = BD_FREE;
}

void bth_failed(struct bt_host *b, const uint8_t *addr, int code, int stage);
static void failed(struct bt_host *b, const uint8_t *addr, int code, int stage) { bth_failed(b, addr, code, stage); }
void bth_failed(struct bt_host *b, const uint8_t *addr, int code, int stage)
{
    memcpy(b->fail.addr, addr, 6);
    b->fail.code = (uint8_t)code; b->fail.stage = (uint8_t)stage;
    b->fail_serial++;
}

void bt_host_event(struct bt_host *b, uint8_t code, const uint8_t *p, size_t n)
{
    struct bt_dev *d;
    switch (code) {
    case 0x03:                                           // Connection Complete
        if (n < 11) return;
        d = by_addr(b, p + 3);
        if (p[0]) {
            say(b, "bt: ..%02x:%02x connection failed (%d)", p + 3, p[0]);
            failed(b, p + 3, p[0], BT_FAIL_CONNECT);
            if (d) { if (d->outgoing && b->sink.paired) b->sink.paired(b->sink.ctx, d->addr, 0); d->state = BD_FREE; }
            return;
        }
        if (!d){uint8_t r[3]={p[1],p[2],0x13};cmd(b,OP_DISCONNECT,r,3);return;}
        d->acl = (uint16_t)((p[1] | p[2] << 8) & 0x0FFF);
        d->encrypted = p[10] != 0;
        if (d->outgoing) start_auth(b,d);
        else d->state = BD_HID;                        // the pad drives: link key, then its channels
        say(b, "bt: ..%02x:%02x connected (%d)", d->addr, d->acl);
        return;
    case 0x04: {                                         // Connection Request
        if (n < 10) return;
        uint8_t key[16];
        int known = b->sink.key_get && b->sink.key_get(b->sink.ctx, p, key) == 0;
        memset(key, 0, sizeof key);
        if (p[9] != 0x01 || (!known && (!b->pairing || (b->targeted_pairing && memcmp(b->pairing_addr,p,6)))) || by_addr(b, p) || !(d = new_dev(b, p))) {
            uint8_t r[7]; memcpy(r, p, 6); r[6] = 0x0F;  // rejected: unacceptable BD_ADDR
            cmd(b, 0x040A, r, 7);
            return;
        }
        d->known = known;
        uint8_t r[7]; memcpy(r, p, 6); r[6] = 0x00;     // become the central (as hosts do for HID)
        cmd(b, OP_ACCEPT_CONN, r, 7);
        return;
    }
    case 0x05:                                           // Disconnection Complete
        if (n < 4 || p[0]) return;
        d = by_acl(b, (uint16_t)((p[1] | p[2] << 8) & 0x0FFF));
        if (d) {
            say(b, "bt: ..%02x:%02x disconnected (reason %d)", d->addr, p[3]);
            if (d->state != BD_UP && p[3] != 0x16) failed(b, d->addr, p[3], BT_FAIL_DROPPED);   // lost while setting up (0x16: we hung up ourselves)
            link_gone(b, d);
        }
        return;
    case 0x06:                                           // Authentication Complete
        if (n < 3) return;
        d = by_acl(b, (uint16_t)((p[1] | p[2] << 8) & 0x0FFF));
        if (!d) return;
        if (p[0]) { say(b, "bt: ..%02x:%02x authentication failed (%d)", d->addr, p[0]); failed(b, d->addr, p[0], BT_FAIL_AUTH); bt_host_disconnect(b, idx(b, d)); return; }
        if (d->state == BD_AUTH && !d->closing) {
            if (d->encrypted) { if (d->outgoing && b->sink.paired) b->sink.paired(b->sink.ctx,d->addr,1); start_sdp(b,d); return; }
            d->state = BD_ENCRYPT;
            uint8_t e[3] = { (uint8_t)d->acl, (uint8_t)(d->acl >> 8), 1 };
            cmd(b, OP_SET_ENCRYPT, e, 3);
        }
        return;
    case 0x08:                                           // Encryption Change
        if (n < 4) return;
        d = by_acl(b, (uint16_t)((p[1] | p[2] << 8) & 0x0FFF));
        if (!d) return;
        if (d->le) { ble_encrypted(b, d, p[0], p[3]); return; }
        if (p[0] || !p[3]) { say(b, "bt: ..%02x:%02x encryption failed (%d)", d->addr, p[0]); bt_host_disconnect(b, idx(b, d)); return; }
        d->encrypted = 1;
        if (d->state == BD_ENCRYPT && !d->closing) {
            if (d->outgoing && b->sink.paired) b->sink.paired(b->sink.ctx, d->addr, 1);
            start_sdp(b,d);
        }
        return;
    case 0x13: {                                         // Number Of Completed Packets
        if (n < 1) return;
        for (int i = 0; i < p[0] && 1 + 4 * (size_t)i + 4 <= n; i++) {
            struct bt_dev *x = by_acl(b, (uint16_t)((p[1 + 4 * i] | p[2 + 4 * i] << 8) & 0x0FFF));
            int k = p[1 + 4 * i + 2] | p[1 + 4 * i + 3] << 8;
            if (x && x->le && b->le_max) b->le_credits += k; else b->acl_credits += k;
        }
        if (b->acl_max && b->acl_credits > b->acl_max) b->acl_credits = b->acl_max;
        if (b->le_max && b->le_credits > b->le_max) b->le_credits = b->le_max;
        return;
    }
    case 0x16:                                           // PIN Code Request (legacy pairing, no SSP)
        if (n >= 6) {                                    // "0000", as hosts use for pads and remotes
            uint8_t r[23] = { 0 };
            memcpy(r, p, 6); r[6] = 4; memcpy(r + 7, "0000", 4);
            cmd(b, OP_PIN_REPLY, r, 23);
            say(b, "bt: ..%02x:%02x legacy PIN pairing (0000)%.0d", p, 0);
        }
        return;
    case 0x17: {                                         // Link Key Request
        if (n < 6) return;
        uint8_t r[22];
        memcpy(r, p, 6);
        if (b->sink.key_get && b->sink.key_get(b->sink.ctx, p, r + 6) == 0) cmd(b, OP_LINK_KEY_REPLY, r, 22);
        else cmd_addr(b, OP_LINK_KEY_NEG, p);
        memset(r, 0, sizeof r);
        return;
    }
    case 0x18:                                           // Link Key Notification: store, never log
        if (n >= 23 && b->sink.key_put) b->sink.key_put(b->sink.ctx, p, p + 6, p[22]);
        return;
    case 0x31: {                                         // IO Capability Request
        if (n < 6) return;
        uint8_t r[9];
        memcpy(r, p, 6);
        r[6] = 0x00;                                     // DisplayOnly: keyboards get a passkey to type, pads "just work"
        r[7] = 0x00;                                     // no OOB data
        r[8] = 0x04;                                     // general bonding, no MITM required
        cmd(b, OP_IO_CAP_REPLY, r, 9);
        return;
    }
    case 0x33:                                           // User Confirmation Request ("just works")
        if (n >= 6) cmd_addr(b, OP_USER_CONFIRM, p);
        return;
    case 0x3B:                                           // User Passkey Notification: show it
        if (n >= 10 && b->sink.passkey) b->sink.passkey(b->sink.ctx, p, (uint32_t)(p[6] | p[7] << 8 | p[8] << 16 | (uint32_t)p[9] << 24));
        return;
    case 0x36:                                           // Simple Pairing Complete
        if (n >= 7 && p[0]) { say(b, "bt: ..%02x:%02x pairing failed (%d)", p + 1, p[0]); failed(b, p + 1, p[0], BT_FAIL_PAIR); }
        return;
    case 0x2F: case 0x22: {                              // (Extended) Inquiry Result with RSSI
        if (n < 15) return;
        const uint8_t *r = p + 1;
        uint32_t cls = (uint32_t)(r[8] | r[9] << 8 | r[10] << 16);
        int rssi = (int8_t)r[13];
        char name[49] = "";
        if (code == 0x2F) {                              // EIR: find the (short or complete) name
            for (size_t o = 15; o + 1 < n; ) {
                uint8_t l = p[o];
                if (!l || o + 1 + l > n) break;
                uint8_t t = p[o + 1];
                if ((t == 0x08 || t == 0x09) && l - 1 < (int)sizeof name) { memcpy(name, p + o + 2, l - 1u); name[l - 1] = 0; }
                o += 1u + l;
            }
        }
        if (b->sink.found) b->sink.found(b->sink.ctx, r, cls, rssi, name);
        return;
    }
    case 0x3E:                                           // LE Meta
        ble_meta(b, p, n);
        return;
    case 0x01:                                           // Inquiry Complete
        b->pairing = 0;
        b->scanning = 0;
        return;
    default:
        return;
    }
}

void bt_host_tick(struct bt_host *b, uint64_t now_us)
{
    ble_tick(b, now_us);
    for (int i=0;i<BT_MAX_DEV;i++) {
        struct bt_dev *d=&b->dev[i];
        if (d->state == BD_FREE || d->state == BD_UP) { d->setup_since=0; continue; }
        if (d->closing) continue;
        if (d->le) {                                     // LE: the set-up bound only
            if (!d->setup_since) d->setup_since = now_us + 1;
            else if (now_us + 1 - d->setup_since >= 40000000) { say(b, "bt: ..%02x:%02x LE setup timed out state%d", d->addr, d->state); bt_host_disconnect(b, i); }
            continue;
        }
        if (!d->setup_since) d->setup_since = now_us + 1;
        if (!d->sdp) d->sdp_since = 0;
        else if (!d->sdp_since) d->sdp_since = now_us + 1;
        uint64_t elapsed = now_us + 1 - d->setup_since;
        if (elapsed >= 40000000) {
            say(b, "bt: ..%02x:%02x setup timed out state%d", d->addr, d->state);
            bt_host_disconnect(b,i);
        } else if (d->sdp && d->sdp_phase < 2 && d->sdp_since && now_us + 1 - d->sdp_since >= 8000000) {
            sdp_give_up(b, d);
        } else if (d->known && !d->drive_setup && d->state == BD_HID && !d->sdp && d->sdp_phase < 2 && elapsed >= 2000000) {
            say(b, "bt: ..%02x:%02x host reconnect setup (%d)", d->addr, (d->ctrl!=0)+(d->intr!=0));
            start_auth(b,d);
        } else if (d->drive_setup && d->state == BD_SDP && !d->sdp) {
            // A transiently full ACL transmit queue may have deferred SDP.
            d->sdp=l2_connect(&b->l2,d->acl,L2_PSM_SDP);
        } else if (d->state == BD_HID && d->drive_setup && d->sdp_phase >= 2) {
            drive_hid(b,d);
        }
    }
}
