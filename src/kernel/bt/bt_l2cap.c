// bt_l2cap.c - L2CAP basic mode + signalling (see bt_l2cap.h). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "bt_l2cap.h"

enum { SIG_REJECT = 1, SIG_CONN_REQ, SIG_CONN_RSP, SIG_CONF_REQ, SIG_CONF_RSP, SIG_DISC_REQ, SIG_DISC_RSP,
       SIG_ECHO_REQ, SIG_ECHO_RSP, SIG_INFO_REQ, SIG_INFO_RSP };

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

void l2_init(struct l2 *l, const struct l2_io *io)
{
    memset(l, 0, sizeof *l);
    l->io = *io;
    l->next_cid = 0x0040;
    l->next_ident = 1;
}

static struct l2_ch *by_lcid(struct l2 *l, uint16_t acl, uint16_t cid)
{
    for (int i = 0; i < L2_MAX_CH; i++)
        if (l->ch[i].state != L2_CLOSED && l->ch[i].acl == acl && l->ch[i].lcid == cid) return &l->ch[i];
    return 0;
}
struct l2_ch *l2_find_psm(struct l2 *l, uint16_t acl, uint16_t psm)
{
    for (int i = 0; i < L2_MAX_CH; i++)
        if (l->ch[i].state != L2_CLOSED && l->ch[i].acl == acl && l->ch[i].psm == psm) return &l->ch[i];
    return 0;
}
static struct l2_ch *alloc(struct l2 *l, uint16_t acl, uint16_t psm)
{
    for (int i = 0; i < L2_MAX_CH; i++)
        if (l->ch[i].state == L2_CLOSED) {
            struct l2_ch *c = &l->ch[i];
            memset(c, 0, sizeof *c);
            c->acl = acl; c->psm = psm; c->rmtu = L2_MTU;
            c->lcid = l->next_cid++;
            if (l->next_cid < 0x0040) l->next_cid = 0x0040;
            return c;
        }
    return 0;
}
static uint8_t ident(struct l2 *l) { uint8_t i = l->next_ident++; if (!l->next_ident) l->next_ident = 1; return i; }

static int frame(struct l2 *l, uint16_t acl, uint16_t cid, const uint8_t *p, size_t n)
{
    uint8_t b[4 + L2_MTU + 8];
    if (n > sizeof b - 4) return -1;
    put16(b, (uint16_t)n); put16(b + 2, cid);
    memcpy(b + 4, p, n);
    return l->io.acl_send(l->io.ctx, acl, b, n + 4);
}
static int signal(struct l2 *l, uint16_t acl, uint8_t code, uint8_t id, const uint8_t *d, uint16_t dl)
{
    uint8_t s[64];
    if (dl > sizeof s - 4) return -1;
    s[0] = code; s[1] = id; put16(s + 2, dl);
    if (dl) memcpy(s + 4, d, dl);
    return frame(l, acl, 0x0001, s, 4u + dl);
}
static void conf_req(struct l2 *l, struct l2_ch *c)
{
    uint8_t d[8];
    put16(d, c->rcid); put16(d + 2, 0);                  // flags
    d[4] = 1; d[5] = 2; put16(d + 6, L2_MTU);           // option MTU
    c->ident = ident(l);
    signal(l, c->acl, SIG_CONF_REQ, c->ident, d, 8);
}
static void close_ch(struct l2 *l, struct l2_ch *c, int reason)
{
    int was = c->state;
    c->state = L2_CLOSED;
    if (was != L2_CLOSED && l->io.closed) l->io.closed(l->io.ctx, c, reason);
}
static void maybe_open(struct l2 *l, struct l2_ch *c)
{
    if (c->state == L2_CONFIG && c->conf == (L2_CONF_OUT_DONE | L2_CONF_IN_DONE)) {
        c->state = L2_OPEN;
        if (l->io.opened) l->io.opened(l->io.ctx, c);
    }
}

static void on_signal(struct l2 *l, uint16_t acl, const uint8_t *p, size_t n)
{
    while (n >= 4) {
        uint8_t code = p[0], id = p[1];
        uint16_t dl = le16(p + 2);
        if (4u + dl > n) { l->bad++; return; }
        const uint8_t *d = p + 4;
        switch (code) {
        case SIG_CONN_REQ: {
            if (dl < 4) { l->bad++; break; }
            uint16_t psm = le16(d), scid = le16(d + 2);
            uint8_t r[8];
            struct l2_ch *c = 0;
            int ok = l->io.accept && l->io.accept(l->io.ctx, acl, psm);
            if (ok) c = alloc(l, acl, psm);
            put16(r, c ? c->lcid : 0); put16(r + 2, scid);
            put16(r + 4, c ? 0 : (ok ? 4 : 2));             // result: success / no resources / PSM refused
            put16(r + 6, 0);
            signal(l, acl, SIG_CONN_RSP, id, r, 8);
            if (c) { c->rcid = scid; c->state = L2_CONFIG; conf_req(l, c); }
            break;
        }
        case SIG_CONN_RSP: {
            if (dl < 8) { l->bad++; break; }
            uint16_t dcid = le16(d), scid = le16(d + 2), res = le16(d + 4);
            struct l2_ch *c = by_lcid(l, acl, scid);
            if (!c || c->state != L2_WAIT_CONN_RSP) break;
            if (res == 1) break;                             // pending: wait
            if (res) { close_ch(l, c, res); break; }
            c->rcid = dcid; c->state = L2_CONFIG;
            conf_req(l, c);
            break;
        }
        case SIG_CONF_REQ: {
            if (dl < 4) { l->bad++; break; }
            struct l2_ch *c = by_lcid(l, acl, le16(d));
            uint8_t r[6];
            if (!c) {                                        // invalid CID
                uint8_t rj[6]; put16(rj, 2); put16(rj + 2, le16(d)); put16(rj + 4, 0);
                signal(l, acl, SIG_REJECT, id, rj, 6);
                break;
            }
            for (size_t o = 4; o + 2 <= dl; ) {              // options: take the peer's MTU
                uint8_t t = d[o] & 0x7F, ol = d[o + 1];
                if (o + 2 + ol > dl) break;
                if (t == 1 && ol == 2) c->rmtu = le16(d + o + 2);
                o += 2u + ol;
            }
            put16(r, c->rcid); put16(r + 2, 0); put16(r + 4, 0);   // success, no options
            signal(l, acl, SIG_CONF_RSP, id, r, 6);
            c->conf |= L2_CONF_IN_DONE;
            maybe_open(l, c);
            break;
        }
        case SIG_CONF_RSP: {
            if (dl < 6) { l->bad++; break; }
            struct l2_ch *c = by_lcid(l, acl, le16(d));
            if (!c || c->state != L2_CONFIG) break;
            uint16_t res = le16(d + 4);
            if (res) { l2_disconnect(l, c); break; }        // we ask only for the default: give up
            c->conf |= L2_CONF_OUT_DONE;
            maybe_open(l, c);
            break;
        }
        case SIG_DISC_REQ: {
            if (dl < 4) { l->bad++; break; }
            uint16_t dcid = le16(d), scid = le16(d + 2);
            struct l2_ch *c = by_lcid(l, acl, dcid);
            uint8_t r[4]; put16(r, dcid); put16(r + 2, scid);
            signal(l, acl, SIG_DISC_RSP, id, r, 4);
            if (c) close_ch(l, c, 0);
            break;
        }
        case SIG_DISC_RSP: {
            if (dl < 4) { l->bad++; break; }
            struct l2_ch *c = by_lcid(l, acl, le16(d + 2));
            if (c) close_ch(l, c, 0);
            break;
        }
        case SIG_ECHO_REQ:
            signal(l, acl, SIG_ECHO_RSP, id, 0, 0);
            break;
        case SIG_INFO_REQ: {
            if (dl < 2) { l->bad++; break; }
            uint8_t r[4]; put16(r, le16(d)); put16(r + 2, 1); // not supported
            signal(l, acl, SIG_INFO_RSP, id, r, 4);
            break;
        }
        case SIG_REJECT: case SIG_ECHO_RSP: case SIG_INFO_RSP:
            break;
        default: {
            uint8_t rj[2]; put16(rj, 0);                     // command not understood
            signal(l, acl, SIG_REJECT, id, rj, 2);
            break;
        }
        }
        p += 4u + dl; n -= 4u + dl;
    }
}

static void on_frame(struct l2 *l, uint16_t acl, const uint8_t *p, size_t n)
{
    if (n < 4) { l->bad++; return; }
    uint16_t len = le16(p), cid = le16(p + 2);
    if ((size_t)len + 4 != n) { l->bad++; return; }
    if (cid == 0x0001) { on_signal(l, acl, p + 4, len); return; }
    struct l2_ch *c = by_lcid(l, acl, cid);
    if (c && c->state == L2_OPEN && l->io.data) l->io.data(l->io.ctx, c, p + 4, len);
}

void l2_on_acl(struct l2 *l, uint16_t hf, const uint8_t *p, size_t n)
{
    uint16_t acl = hf & 0x0FFF;
    int pb = (hf >> 12) & 3;
    if (pb == 2 || pb == 0) {                            // start of an L2CAP frame
        if (n < 4) { l->bad++; return; }
        size_t need = (size_t)le16(p) + 4;
        if (need == n) { on_frame(l, acl, p, n); l->rx_need = 0; return; }
        if (need > sizeof l->rx || n > need) { l->bad++; l->rx_need = 0; return; }
        memcpy(l->rx, p, n);
        l->rx_have = n; l->rx_need = need; l->rx_acl = acl;
        return;
    }
    if (pb == 1) {                                       // continuation
        if (!l->rx_need || acl != l->rx_acl || l->rx_have + n > l->rx_need) { l->bad++; l->rx_need = 0; return; }
        memcpy(l->rx + l->rx_have, p, n);
        l->rx_have += n;
        if (l->rx_have == l->rx_need) { l->rx_need = 0; on_frame(l, acl, l->rx, l->rx_have); }
    }
}

struct l2_ch *l2_connect(struct l2 *l, uint16_t acl, uint16_t psm)
{
    struct l2_ch *c = alloc(l, acl, psm);
    if (!c) return 0;
    uint8_t d[4]; put16(d, psm); put16(d + 2, c->lcid);
    c->ident = ident(l);
    c->state = L2_WAIT_CONN_RSP;
    if (signal(l, acl, SIG_CONN_REQ, c->ident, d, 4)) { c->state = L2_CLOSED; return 0; }
    return c;
}

int l2_send(struct l2 *l, struct l2_ch *c, const uint8_t *p, size_t n)
{
    if (!c || c->state != L2_OPEN || n > c->rmtu) return -1;
    return frame(l, c->acl, c->rcid, p, n);
}

int l2_disconnect(struct l2 *l, struct l2_ch *c)
{
    if (!c || c->state == L2_CLOSED) return -1;
    uint8_t d[4]; put16(d, c->rcid); put16(d + 2, c->lcid);
    c->ident = ident(l);
    c->state = L2_WAIT_DISC;
    return signal(l, c->acl, SIG_DISC_REQ, c->ident, d, 4);
}

void l2_link_down(struct l2 *l, uint16_t acl)
{
    for (int i = 0; i < L2_MAX_CH; i++)
        if (l->ch[i].state != L2_CLOSED && l->ch[i].acl == acl) close_ch(l, &l->ch[i], -1);
    if (l->rx_need && l->rx_acl == acl) l->rx_need = 0;
}
