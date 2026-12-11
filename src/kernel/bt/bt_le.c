// bt_le.c - Bluetooth Low Energy HID host (see bt_host.h): scanning, the
// connection as central, LE legacy pairing ("just works", Core Vol 3 Part H),
// bonding (LTK, EDIV, Rand), and HID over GATT (HOGP 1.0: the HID service,
// its report map, report references, notifications). Written from the
// Bluetooth Core specification and the HOGP / HIDS specifications.
// Pure C (test/bt_host). GPL-2.0-or-later (this project).
#include <string.h>
#include "bt_host.h"
#include "bt_h4.h"
#include "bt_aes.h"

#define CID_ATT   4
#define CID_LESIG 5
#define CID_SMP   6
#define ATT_MTU   23

enum { SMP_IDLE, SMP_WAIT_RSP, SMP_WAIT_CONFIRM, SMP_WAIT_RANDOM, SMP_ENCRYPTING, SMP_ENC_STORED, SMP_DONE };
enum { G_NONE, G_SVC, G_CHR, G_DESC, G_MAP, G_REF, G_CCCD, G_UP };
enum { LEI_IDLE, LEI_BG, LEI_TARGET, LEI_CANCEL };

static void cmd(struct bt_host *b, uint16_t op, const void *p, uint8_t n) { hci_cmd(b->hci, op, p, n, 0, 0); }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wipe(void *p, size_t n) { volatile uint8_t *q = p; while (n--) *q++ = 0; }
static int didx(struct bt_host *b, struct bt_dev *d) { return (int)(d - b->dev); }

// ---- LE legacy pairing crypto (Vol 3 Part H 2.2.3, 2.2.4) --------------
// All values little-endian, as they go over the air; AES wants them reversed.
static void rev(uint8_t *o, const uint8_t *i, int n) { for (int k = 0; k < n; k++) o[k] = i[n - 1 - k]; }
static void e_le(const uint8_t k[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t K[16], I[16], O[16];
    rev(K, k, 16); rev(I, in, 16);
    bt_aes128(K, I, O);
    rev(out, O, 16);
    wipe(K, 16);
}
void ble_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7],
            uint8_t iat, const uint8_t ia[6], uint8_t rat, const uint8_t ra[6], uint8_t out[16])
{
    uint8_t p1[16], p2[16], t[16];
    p1[0] = iat; p1[1] = rat; memcpy(p1 + 2, preq, 7); memcpy(p1 + 9, pres, 7);
    memcpy(p2, ra, 6); memcpy(p2 + 6, ia, 6); memset(p2 + 12, 0, 4);
    for (int i = 0; i < 16; i++) t[i] = (uint8_t)(r[i] ^ p1[i]);
    e_le(k, t, t);
    for (int i = 0; i < 16; i++) t[i] ^= p2[i];
    e_le(k, t, out);
}
void ble_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16])
{
    uint8_t r[16];
    memcpy(r, r2, 8); memcpy(r + 8, r1, 8);
    e_le(k, r, out);
}

// ---- sending on the fixed channels ----------------------------------
static int le_put(struct bt_host *b, struct bt_dev *d, const uint8_t *f, size_t n)
{
    uint8_t pkt[5 + 72];
    int *cr = b->le_max ? &b->le_credits : &b->acl_credits;
    if (*cr <= 0) return -1;
    size_t k = h4_acl(pkt, sizeof pkt, d->acl, 0, f, (uint16_t)n);   // LE: "first, non-flushable"
    if (!k || b->acl_out(b->acl_ctx, pkt, k)) return -1;
    (*cr)--;
    return 0;
}
static void le_send(struct bt_host *b, struct bt_dev *d, uint16_t cid, const uint8_t *p, size_t n)
{
    struct ble *l = &d->ble;
    uint8_t f[4 + 64];
    if (n > 64) return;
    put16(f, (uint16_t)n); put16(f + 2, cid); memcpy(f + 4, p, n);
    if (l->txn < BLE_TXQ && (l->txn || le_put(b, d, f, n + 4))) {   // no buffer now: ble_tick sends it
        memcpy(l->tx[l->txn], f, n + 4); l->txlen[l->txn] = (uint8_t)(n + 4); l->txn++;
    }
    wipe(f, sizeof f);
}

// ---- SMP --------------------------------------------------------------
static void smp_fail(struct bt_host *b, struct bt_dev *d, uint8_t reason, int send)
{
    if (send) { uint8_t r[2] = { 0x05, reason }; le_send(b, d, CID_SMP, r, 2); }
    bth_say(b, "bt: ..%02x:%02x LE pairing failed (%d)", d->addr, reason);
    bth_failed(b, d->addr, reason, BT_FAIL_PAIR);
    d->ble.smp = SMP_IDLE;
    bt_host_disconnect(b, didx(b, d));
}
static void smp_pair(struct bt_host *b, struct bt_dev *d)
{
    // NoInputNoOutput ("just works"), bonding, no MITM / SC; we hand out no
    // keys and ask for the device's encryption and identity keys.
    static const uint8_t req[7] = { 0x01, 0x03, 0x00, 0x01, 16, 0x00, 0x03 };
    memcpy(d->ble.preq, req, 7);
    d->ble.smp = SMP_WAIT_RSP;
    le_send(b, d, CID_SMP, req, 7);
}
static void start_enc(struct bt_host *b, struct bt_dev *d, const uint8_t rnd[8], const uint8_t ediv[2], const uint8_t key[16])
{
    uint8_t p[28];
    put16(p, d->acl); memcpy(p + 2, rnd, 8); memcpy(p + 10, ediv, 2); memcpy(p + 12, key, 16);
    cmd(b, 0x2019, p, 28);
    wipe(p, sizeof p);
}
static int bonded(struct bt_host *b, const uint8_t a[6], uint8_t *at, uint8_t ltk[16], uint8_t ediv[2], uint8_t rnd[8])
{
    return b->sink.le_key_get && b->sink.le_key_get(b->sink.ctx, a, at, ltk, ediv, rnd) == 0;
}
static void gatt_start(struct bt_host *b, struct bt_dev *d);

static void smp_rx(struct bt_host *b, struct bt_dev *d, const uint8_t *p, size_t n)
{
    struct ble *l = &d->ble;
    uint8_t tk[16] = { 0 }, c[16];
    if (!n) return;
    switch (p[0]) {
    case 0x02:                                           // Pairing Response
        if (l->smp != SMP_WAIT_RSP || n < 7) return;
        memcpy(l->pres, p, 7);
        if (!b->sink.random || b->sink.random(b->sink.ctx, l->mrand, 16)) { smp_fail(b, d, 0x08, 1); return; }
        ble_c1(tk, l->mrand, l->preq, l->pres, 0, b->le_addr, l->atype, d->addr, c);
        { uint8_t m[17] = { 0x03 }; memcpy(m + 1, c, 16); le_send(b, d, CID_SMP, m, 17); }
        l->smp = SMP_WAIT_CONFIRM;
        return;
    case 0x03:                                           // Pairing Confirm
        if (l->smp != SMP_WAIT_CONFIRM || n < 17) return;
        memcpy(l->sconf, p + 1, 16);
        { uint8_t m[17] = { 0x04 }; memcpy(m + 1, l->mrand, 16); le_send(b, d, CID_SMP, m, 17); }
        l->smp = SMP_WAIT_RANDOM;
        return;
    case 0x04: {                                         // Pairing Random
        if (l->smp != SMP_WAIT_RANDOM || n < 17) return;
        ble_c1(tk, p + 1, l->preq, l->pres, 0, b->le_addr, l->atype, d->addr, c);
        if (memcmp(c, l->sconf, 16)) { smp_fail(b, d, 0x04, 1); return; }   // confirm value failed
        uint8_t stk[16], zero[10] = { 0 };
        ble_s1(tk, p + 1, l->mrand, stk);
        int ks = l->preq[4] < l->pres[4] ? l->preq[4] : l->pres[4];
        if (ks < 7 || ks > 16) { smp_fail(b, d, 0x06, 1); return; }        // encryption key size
        memset(stk + ks, 0, (size_t)(16 - ks));
        l->smp = SMP_ENCRYPTING;
        start_enc(b, d, zero, zero, stk);
        wipe(stk, 16);
        return;
    }
    case 0x05:                                           // Pairing Failed
        if (n >= 2) smp_fail(b, d, p[1], 0);
        return;
    case 0x06:                                           // Encryption Information: the LTK
        if (n >= 17) { memcpy(l->ltk, p + 1, 16); l->got_keys |= 1; }
        return;
    case 0x07:                                           // Master Identification: EDIV, Rand
        if (n < 11 || !(l->got_keys & 1)) return;
        memcpy(l->ediv, p + 1, 2); memcpy(l->rnd, p + 3, 8);
        l->got_keys |= 2;
        if (b->sink.le_key_put) b->sink.le_key_put(b->sink.ctx, d->addr, l->atype, l->ltk, l->ediv, l->rnd);
        bth_say(b, "bt: ..%02x:%02x LE bonded%.0d", d->addr, 0);
        if (d->outgoing && b->sink.paired) b->sink.paired(b->sink.ctx, d->addr, 1);
        wipe(l->ltk, 16);
        b->le_bonds_changed = 1;
        return;
    case 0x0B:                                           // Security Request
        if (l->smp == SMP_IDLE && !d->encrypted) {
            uint8_t at, k[16], e[2], r[8];
            if (bonded(b, d->addr, &at, k, e, r)) { l->smp = SMP_ENC_STORED; start_enc(b, d, r, e, k); }
            else smp_pair(b, d);
            wipe(k, 16);
        }
        return;
    case 0x01:                                           // Pairing Request: we are the central
        { uint8_t r[2] = { 0x05, 0x07 }; le_send(b, d, CID_SMP, r, 2); }
        return;
    default:
        return;
    }
}

void ble_encrypted(struct bt_host *b, struct bt_dev *d, int status, int on)
{
    struct ble *l = &d->ble;
    if (status || !on) {
        bth_say(b, "bt: ..%02x:%02x LE encryption failed (%d)", d->addr, status);
        if (l->smp == SMP_ENC_STORED && !d->closing) { smp_pair(b, d); return; }   // the device lost our bond: pair again
        bth_failed(b, d->addr, status ? status : 0x05, BT_FAIL_AUTH);
        bt_host_disconnect(b, didx(b, d));
        return;
    }
    d->encrypted = 1;
    l->smp = SMP_DONE;
    gatt_start(b, d);
}

// ---- GATT client: HID service discovery --------------------------------
static struct ble_chr *chr_for(struct ble *l, uint16_t h)
{
    struct ble_chr *best = 0;
    for (int i = 0; i < l->nch; i++) if (l->ch[i].val < h && (!best || l->ch[i].val > best->val)) best = &l->ch[i];
    return best;
}
static void att_req(struct bt_host *b, struct bt_dev *d, const uint8_t *q, size_t n)
{
    d->ble.busy = 1;
    le_send(b, d, CID_ATT, q, n);
}
static void hid_up(struct bt_host *b, struct bt_dev *d)
{
    d->state = BD_UP;
    d->ble.gatt = G_UP;
    bth_say(b, "bt: ..%02x:%02x LE HID up (%d)", d->addr, (int)d->dlen);
    if (b->sink.hid_up) b->sink.hid_up(b->sink.ctx, didx(b, d), d->vid, d->pid, d->desc, d->dlen);
}
static void gatt_next(struct bt_host *b, struct bt_dev *d)
{
    struct ble *l = &d->ble;
    uint8_t q[8];
    for (;;) {
        switch (l->gatt) {
        case G_SVC:
            q[0] = 0x10; put16(q + 1, l->cur); put16(q + 3, 0xFFFF); put16(q + 5, 0x2800);
            att_req(b, d, q, 7); return;
        case G_CHR:
        case G_DESC:
            if (l->cur > l->hid_end || !l->cur) { l->gatt++; l->cur = l->hid_start; continue; }
            q[0] = l->gatt == G_CHR ? 0x08 : 0x04; put16(q + 1, l->cur); put16(q + 3, l->hid_end);
            if (l->gatt == G_CHR) { put16(q + 5, 0x2803); att_req(b, d, q, 7); }
            else att_req(b, d, q, 5);
            return;
        case G_MAP:
            if (!l->map_h || d->dlen >= sizeof d->desc) { l->gatt = G_REF; l->idx = 0; continue; }
            if (!d->dlen) { q[0] = 0x0A; put16(q + 1, l->map_h); att_req(b, d, q, 3); }
            else { q[0] = 0x0C; put16(q + 1, l->map_h); put16(q + 3, (uint16_t)d->dlen); att_req(b, d, q, 5); }
            return;
        case G_REF:
            while (l->idx < l->nch && !(l->ch[l->idx].uuid == 0x2A4D && l->ch[l->idx].ref)) l->idx++;
            if (l->idx >= l->nch) { l->gatt = G_CCCD; l->idx = 0; continue; }
            q[0] = 0x0A; put16(q + 1, l->ch[l->idx].ref); att_req(b, d, q, 3);
            return;
        case G_CCCD:
            // input reports; without a Report Reference a report is taken as input
            while (l->idx < l->nch && !(l->ch[l->idx].uuid == 0x2A4D && l->ch[l->idx].type <= 1 && l->ch[l->idx].cccd)) l->idx++;
            if (l->idx >= l->nch) { hid_up(b, d); return; }
            q[0] = 0x12; put16(q + 1, l->ch[l->idx].cccd); q[3] = 1; q[4] = 0;
            att_req(b, d, q, 5);
            return;
        default:
            return;
        }
    }
}
static void gatt_start(struct bt_host *b, struct bt_dev *d)
{
    if (d->ble.gatt != G_NONE) return;
    d->state = BD_HID;
    d->ble.gatt = G_SVC; d->ble.cur = 1;
    gatt_next(b, d);
}
static void step_done(struct bt_host *b, struct bt_dev *d)        // a discovery pass ended
{
    struct ble *l = &d->ble;
    if (l->gatt == G_SVC && !l->hid_start) {
        bth_say(b, "bt: ..%02x:%02x has no HID service%.0d", d->addr, 0);
        bth_failed(b, d->addr, 0x11, BT_FAIL_DROPPED);
        bt_host_disconnect(b, didx(b, d));
        return;
    }
    if (l->gatt == G_REF || l->gatt == G_CCCD) l->idx++;
    else { l->gatt++; l->cur = l->hid_start; }
}

static void att_rx(struct bt_host *b, struct bt_dev *d, const uint8_t *p, size_t n)
{
    struct ble *l = &d->ble;
    if (!n) return;
    uint8_t op = p[0];
    if (op == 0x1B || op == 0x1D) {                      // notification / indication
        if (op == 0x1D) { uint8_t c = 0x1E; le_send(b, d, CID_ATT, &c, 1); }
        if (n < 3 || d->state != BD_UP || !b->sink.hid_input) return;
        uint16_t h = le16(p + 1);
        for (int i = 0; i < l->nch; i++)
            if (l->ch[i].val == h && l->ch[i].uuid == 0x2A4D) {
                uint8_t f[2 + ATT_MTU + 64]; size_t k = 0;
                if (n - 3 > sizeof f - 2) return;
                f[k++] = 0xA1;                           // as a Classic HID input report (HIDP DATA|Input)
                if (l->ch[i].id) f[k++] = l->ch[i].id;
                memcpy(f + k, p + 3, n - 3); k += n - 3;
                b->sink.hid_input(b->sink.ctx, didx(b, d), f, k);
                return;
            }
        return;
    }
    if (op == 0x02) { uint8_t r[3] = { 0x03, ATT_MTU, 0 }; le_send(b, d, CID_ATT, r, 3); return; }   // their MTU exchange
    if (!(op & 1) && op <= 0x20) {                       // any other request to our (empty) server
        uint8_t r[5] = { 0x01, op, 0, 0, 0x06 };
        le_send(b, d, CID_ATT, r, 5);
        return;
    }
    if (!l->busy) return;
    l->busy = 0;
    switch (op) {
    case 0x01:                                           // Error Response: this pass / item is over
        step_done(b, d);
        if (d->closing) return;
        break;
    case 0x11: {                                         // Read By Group Type: services
        size_t el = n > 1 ? p[1] : 0;
        if (el < 6) { step_done(b, d); break; }
        uint16_t last = 0;
        for (size_t o = 2; o + el <= n; o += el) {
            uint16_t s = le16(p + o), e = le16(p + o + 2);
            if (el == 6 && le16(p + o + 4) == 0x1812 && !l->hid_start) { l->hid_start = s; l->hid_end = e; }
            last = e;
        }
        if (last == 0xFFFF || last < l->cur) step_done(b, d); else l->cur = (uint16_t)(last + 1);
        break;
    }
    case 0x09: {                                         // Read By Type: characteristic declarations
        size_t el = n > 1 ? p[1] : 0;
        if (el < 7) { step_done(b, d); break; }
        uint16_t last = 0;
        for (size_t o = 2; o + el <= n; o += el) {
            last = le16(p + o);
            if (l->nch < BLE_MAX_CHR) {
                struct ble_chr *c = &l->ch[l->nch++];
                memset(c, 0, sizeof *c);
                c->val = le16(p + o + 3);
                c->uuid = el == 7 ? le16(p + o + 5) : 0;
                if (c->uuid == 0x2A4B && !l->map_h) l->map_h = c->val;
            }
        }
        if (last < l->cur) step_done(b, d); else l->cur = (uint16_t)(last + 1);
        break;
    }
    case 0x05: {                                         // Find Information: descriptors
        size_t el = n > 1 ? (p[1] == 1 ? 4 : 18) : 0;
        if (!el) { step_done(b, d); break; }
        uint16_t last = 0;
        for (size_t o = 2; o + el <= n; o += el) {
            uint16_t h = le16(p + o);
            last = h;
            if (el != 4) continue;
            uint16_t u = le16(p + o + 2);
            struct ble_chr *c = (u == 0x2902 || u == 0x2908) ? chr_for(l, h) : 0;
            if (c && u == 0x2902 && !c->cccd) c->cccd = h;
            if (c && u == 0x2908 && !c->ref) c->ref = h;
        }
        if (last < l->cur) step_done(b, d); else l->cur = (uint16_t)(last + 1);
        break;
    }
    case 0x0B:                                           // Read: report map start, or a report reference
    case 0x0D:                                           // Read Blob: more of the report map
        if (l->gatt == G_MAP) {
            size_t k = n - 1;
            if (k > sizeof d->desc - d->dlen) k = sizeof d->desc - d->dlen;
            memcpy(d->desc + d->dlen, p + 1, k); d->dlen += k;
            if (n - 1 < ATT_MTU - 1) step_done(b, d);
        } else if (l->gatt == G_REF) {
            if (n >= 3) { l->ch[l->idx].id = p[1]; l->ch[l->idx].type = p[2]; }
            l->idx++;
        }
        break;
    case 0x13:                                           // Write Response (a CCCD)
        if (l->gatt == G_CCCD) l->idx++;
        break;
    default:
        return;
    }
    gatt_next(b, d);
}

// LE signalling: accept a connection parameter update (remotes ask for a
// slower interval to save battery), refuse the rest.
static void lesig_rx(struct bt_host *b, struct bt_dev *d, const uint8_t *p, size_t n)
{
    if (n < 4) return;
    if (p[0] == 0x12 && n >= 12) {
        uint8_t r[6] = { 0x13, p[1], 2, 0, 0, 0 };
        le_send(b, d, CID_LESIG, r, 6);
        uint8_t u[14];
        put16(u, d->acl); memcpy(u + 2, p + 4, 8); put16(u + 10, 0); put16(u + 12, 0);
        cmd(b, 0x2013, u, 14);
    } else if (!(p[0] & 1) || p[0] == 0x14) {            // a request (or LE credit connection): command not understood
        uint8_t r[6] = { 0x01, p[1], 2, 0, 0, 0 };
        le_send(b, d, CID_LESIG, r, 6);
    }
}

void ble_acl(struct bt_host *b, struct bt_dev *d, const uint8_t *l2, size_t n)
{
    if (n < 4 || (size_t)le16(l2) + 4 > n) return;
    size_t len = le16(l2);
    uint16_t cid = le16(l2 + 2);
    if (cid == CID_ATT) att_rx(b, d, l2 + 4, len);
    else if (cid == CID_SMP) smp_rx(b, d, l2 + 4, len);
    else if (cid == CID_LESIG) lesig_rx(b, d, l2 + 4, len);
}

// ---- scanning, connecting ---------------------------------------------
void ble_scan(struct bt_host *b, int on)
{
    if (on) {
        if (b->le_init == LEI_BG) { cmd(b, 0x200E, 0, 0); b->le_init = LEI_CANCEL; }
        static const uint8_t prm[7] = { 0x01, 0x30, 0x00, 0x30, 0x00, 0x00, 0x00 };   // active (names come in scan responses)
        cmd(b, 0x200B, prm, 7);
        b->le_scan_until = 0;
    }
    uint8_t en[2] = { (uint8_t)(on != 0), 0 };
    cmd(b, 0x200C, en, 2);
    b->le_scanning = on;
}

static void adv(struct bt_host *b, const uint8_t *p, size_t n)
{
    if (n < 1 || p[0] != 1) return;                     // one report per event, as controllers send them
    const uint8_t *r = p + 1;
    n--;
    if (n < 10 || n < 10u + r[8]) return;
    if (r[0] > 4) return;
    const uint8_t *d = r + 9;
    uint8_t dl = r[8];
    char name[49] = "";
    unsigned app = 0;
    int hid = 0;
    for (size_t o = 0; o + 1 < dl; ) {
        uint8_t l = d[o];
        if (!l || o + 1 + l > dl) break;
        uint8_t t = d[o + 1]; const uint8_t *v = d + o + 2; unsigned vl = l - 1u;
        if ((t == 0x08 || t == 0x09) && (t == 0x09 || !name[0])) { unsigned k = vl < sizeof name - 1 ? vl : sizeof name - 1; memcpy(name, v, k); name[k] = 0; }
        else if (t == 0x19 && vl >= 2) app = le16(v);
        else if (t == 0x02 || t == 0x03) for (unsigned i = 0; i + 1 < vl; i += 2) if (le16(v + i) == 0x1812) hid = 1;
        o += 1u + l;
    }
    if (r[0] == 0x01) hid = 1;                           // directed at us: a bonded device calling back
    if (b->sink.le_found) b->sink.le_found(b->sink.ctx, r + 2, r[1], app, hid, name);
}

static void le_create(struct bt_host *b, int accept_list, const uint8_t a[6], uint8_t at)
{
    uint8_t p[25] = { 0x60, 0x00, 0x30, 0x00 };          // scan 60 ms, window 30 ms
    p[4] = (uint8_t)accept_list; p[5] = at;
    if (a) memcpy(p + 6, a, 6);
    p[12] = 0;                                           // our public address
    put16(p + 13, 0x0008); put16(p + 15, 0x0010);        // interval 10-20 ms
    put16(p + 17, 0); put16(p + 19, 0x0190);             // latency 0, supervision 4 s
    cmd(b, 0x200D, p, 25);
    b->le_init = accept_list ? LEI_BG : LEI_TARGET;
}

int bt_host_connect_le(struct bt_host *b, const uint8_t addr[6], uint8_t atype)
{
    if (bth_by_addr(b, addr)) return -1;
    struct bt_dev *d = bth_new_dev(b, addr);
    if (!d) return -1;
    d->le = 1; d->ble.atype = atype; d->outgoing = 1; d->drive_setup = 1;
    if (b->le_scanning) ble_scan(b, 0);                  // initiating and scanning do not mix on every controller
    if (b->le_init == LEI_BG) { cmd(b, 0x200E, 0, 0); b->le_init = LEI_CANCEL; }
    else if (b->le_init == LEI_IDLE) le_create(b, 0, addr, atype);
    bth_say(b, "bt: LE connecting to ..%02x:%02x%.0d", addr, 0);
    return didx(b, d);
}

int ble_cancel(struct bt_host *b, struct bt_dev *d)
{
    if (!d->le || d->state != BD_CONNECTING) return 0;
    if (b->le_init == LEI_TARGET) { cmd(b, 0x200E, 0, 0); b->le_init = LEI_CANCEL; }
    d->state = BD_FREE;
    return 1;
}

static struct bt_dev *pending_target(struct bt_host *b)
{
    for (int i = 0; i < BT_MAX_DEV; i++) if (b->dev[i].le && b->dev[i].state == BD_CONNECTING) return &b->dev[i];
    return 0;
}

static void conn_complete(struct bt_host *b, const uint8_t *p, size_t n)
{
    if (n < 12) return;
    uint8_t st = p[1], at = p[5];
    uint16_t h = (uint16_t)(le16(p + 2) & 0x0FFF);
    const uint8_t *a = p + 6;
    int was = b->le_init;
    b->le_init = LEI_IDLE;
    struct bt_dev *d = bth_by_addr(b, a);
    if (st) {
        if (d && d->le && d->state == BD_CONNECTING && st != 0x02) {
            bth_say(b, "bt: ..%02x:%02x LE connection failed (%d)", a, st);
            bth_failed(b, a, st, BT_FAIL_CONNECT);
            d->state = BD_FREE;
        }
        struct bt_dev *t = pending_target(b);            // a background attempt was cancelled for this one
        if (t && (was == LEI_CANCEL || st != 0x02)) le_create(b, 0, t->addr, t->ble.atype);
        return;
    }
    uint8_t kat, k[16], e[2], r[8];
    int known = bonded(b, a, &kat, k, e, r);
    if (!d || !d->le || d->state != BD_CONNECTING) {
        if (!d && known) { d = bth_new_dev(b, a); if (d) { d->le = 1; d->known = 1; } }
        else d = 0;
        if (!d) { uint8_t x[3] = { (uint8_t)h, (uint8_t)(h >> 8), 0x13 }; cmd(b, 0x0406, x, 3); wipe(k, 16); return; }
    }
    d->acl = h; d->ble.atype = at;
    d->state = BD_AUTH;
    bth_say(b, "bt: ..%02x:%02x LE connected (%d)", d->addr, h);
    if (known) { d->ble.smp = SMP_ENC_STORED; start_enc(b, d, r, e, k); }
    else smp_pair(b, d);
    wipe(k, 16);
    struct bt_dev *t = pending_target(b);
    if (t) le_create(b, 0, t->addr, t->ble.atype);
}

void ble_meta(struct bt_host *b, const uint8_t *p, size_t n)
{
    if (!n) return;
    if (p[0] == 0x02) adv(b, p + 1, n - 1);
    else if (p[0] == 0x01 || p[0] == 0x0A) conn_complete(b, p, n);
}

static void le_buf_done(void *ctx, uint16_t op, int st, const uint8_t *r, size_t n)
{
    (void)op;
    struct bt_host *b = ctx;
    if (!st && n >= 3 && le16(r) && r[2]) { b->le_max = r[2]; b->le_credits = r[2]; }
}
void ble_start(struct bt_host *b)
{
    hci_cmd(b->hci, 0x2002, 0, 0, le_buf_done, b);      // LE buffers (0: shared with Classic)
    b->le_bonds_changed = 1;
}

// Background: page bonded LE devices through the accept list, so a remote
// that wakes and advertises is taken at once; send what lacked a buffer.
void ble_tick(struct bt_host *b, uint64_t now)
{
    for (int i = 0; i < BT_MAX_DEV; i++) {
        struct ble *l = &b->dev[i].ble;
        if (!b->dev[i].le || b->dev[i].state == BD_FREE) { l->txn = 0; continue; }
        while (l->txn && le_put(b, &b->dev[i], l->tx[0], l->txlen[0]) == 0) {
            memmove(l->tx[0], l->tx[1], sizeof l->tx[0] * (BLE_TXQ - 1));
            memmove(l->txlen, l->txlen + 1, BLE_TXQ - 1);
            l->txn--;
        }
    }
    if (b->le_scanning) {
        if (!b->le_scan_until) b->le_scan_until = now + 11000000;
        else if (now >= b->le_scan_until) ble_scan(b, 0);
        return;
    }
    if (b->le_init != LEI_IDLE || pending_target(b) || !b->sink.le_bonded) return;
    if (!b->le_bonds_changed && now < b->le_rearm_at) return;
    b->le_bonds_changed = 0;
    b->le_rearm_at = now + 5000000;
    uint8_t a[6], at;
    int any = 0;
    for (int i = 0; b->sink.le_bonded(b->sink.ctx, i, a, &at) == 0; i++) {
        if (bth_by_addr(b, a)) continue;
        if (!any) cmd(b, 0x2010, 0, 0);                 // clear the accept list
        uint8_t q[7] = { at };
        memcpy(q + 1, a, 6);
        cmd(b, 0x2011, q, 7);
        any = 1;
    }
    if (any) le_create(b, 1, 0, 0);
}
