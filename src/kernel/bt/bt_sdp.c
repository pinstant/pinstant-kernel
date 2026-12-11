// bt_sdp.c - minimal SDP client (see bt_sdp.h). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "bt_sdp.h"

#define PDU_SSA_REQ 0x06
#define PDU_SSA_RSP 0x07
#define PDU_ERROR   0x01

static void be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static size_t build(struct sdp_client *c, uint8_t *o, size_t cap)
{
    size_t cl = 1u + c->cont[0];
    size_t plen = 5 + 2 + 7 + cl;                // search seq, max bytes, attr seq, cont
    if (cap < 5 + plen) return 0;
    o[0] = PDU_SSA_REQ; be16(o + 1, ++c->tid); be16(o + 3, (uint16_t)plen);
    uint8_t *q = o + 5;
    q[0] = 0x35; q[1] = 3; q[2] = 0x19; be16(q + 3, c->uuid);          // seq { UUID16 }
    be16(q + 5, 0x0240);   // max attribute bytes per response: the PDU fits our 672-byte MTU even if the server ignores it
    q[7] = 0x35; q[8] = 5; q[9] = 0x0A; be16(q + 10, c->alo); be16(q + 12, c->ahi);   // seq { uint32 range }
    memcpy(q + 14, c->cont, cl);
    return 5 + plen;
}

size_t sdp_start(struct sdp_client *c, uint16_t uuid, uint16_t alo, uint16_t ahi, uint8_t *out, size_t cap)
{
    uint16_t tid = c->tid;
    memset(c, 0, sizeof *c);
    c->tid = tid; c->uuid = uuid; c->alo = alo; c->ahi = ahi;
    c->busy = 1;
    return build(c, out, cap);
}

int sdp_on_pdu(struct sdp_client *c, const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *outn)
{
    *outn = 0;
    if (!c->busy || n < 5 || rd16(p + 1) != c->tid) return -1;
    size_t plen = rd16(p + 3);
    if (5 + plen > n) { c->busy = 0; return -1; }
    if (p[0] != PDU_SSA_RSP || plen < 3) { c->busy = 0; return -1; }
    const uint8_t *q = p + 5;
    size_t bc = rd16(q);
    if (2 + bc + 1 > plen) { c->busy = 0; return -1; }
    uint8_t cl = q[2 + bc];
    if (cl > 16 || 2 + bc + 1 + cl > plen) { c->busy = 0; return -1; }
    if (c->acc_n + bc > sizeof c->acc) { c->busy = 0; return -1; }
    memcpy(c->acc + c->acc_n, q + 2, bc);
    c->acc_n += bc;
    if (!cl) { c->busy = 0; return 1; }
    memcpy(c->cont, q + 2 + bc, 1u + cl);
    *outn = build(c, out, cap);
    if (!*outn) { c->busy = 0; return -1; }
    return 0;
}

int sde_get(const uint8_t *p, size_t n, int *type, const uint8_t **val, size_t *vlen, size_t *total)
{
    if (!n) return -1;
    int t = p[0] >> 3, sz = p[0] & 7;
    size_t h = 1, l;
    if (t == 0) l = 0;                                       // nil
    else if (sz <= 4) {
        if (t == 4 || t == 6 || t == 7 || t == 8) return -1; // text, sequences, URL: need a length field
        l = (size_t)1 << sz;
    } else {
        int lb = sz == 5 ? 1 : sz == 6 ? 2 : 4;
        if (n < 1u + (size_t)lb) return -1;
        l = 0;
        for (int i = 0; i < lb; i++) l = (l << 8) | p[1 + i];
        h += (size_t)lb;
    }
    if (h + l > n) return -1;
    *type = t; *val = p + h; *vlen = l; *total = h + l;
    return 0;
}

int sde_uint(const uint8_t *el, size_t n, uint32_t *v)
{
    int t; const uint8_t *val; size_t vl, tot;
    if (sde_get(el, n, &t, &val, &vl, &tot) || t != 1 || vl > 4) return -1;
    uint32_t x = 0;
    for (size_t i = 0; i < vl; i++) x = (x << 8) | val[i];
    *v = x;
    return 0;
}

// An attribute list is seq { uint16 id, value, uint16 id, value ... }; a
// search response wraps one list per matching record in an outer sequence.
static int find_depth(const uint8_t *p, size_t n, uint16_t id, const uint8_t **el, size_t *elen, int depth)
{
    int t; const uint8_t *val; size_t vl, tot;
    if (depth > 2 || sde_get(p, n, &t, &val, &vl, &tot) || t != 6) return -1;
    int t2; const uint8_t *v2; size_t l2, tot2;
    if (!vl || sde_get(val, vl, &t2, &v2, &l2, &tot2)) return -1;
    if (t2 == 1 && l2 == 2) {                                  // an id/value list
        size_t o = 0;
        while (o < vl) {
            if (sde_get(val + o, vl - o, &t2, &v2, &l2, &tot2) || t2 != 1 || l2 != 2) return -1;
            uint16_t aid = (uint16_t)(v2[0] << 8 | v2[1]);
            o += tot2;
            int t3; const uint8_t *v3; size_t l3, tot3;
            if (sde_get(val + o, vl - o, &t3, &v3, &l3, &tot3)) return -1;
            if (aid == id) { *el = val + o; *elen = tot3; return 0; }
            o += tot3;
        }
        return -1;
    }
    for (size_t o = 0; o < vl; ) {                             // a list of lists
        if (sde_get(val + o, vl - o, &t2, &v2, &l2, &tot2)) return -1;
        if (find_depth(val + o, tot2, id, el, elen, depth + 1) == 0) return 0;
        o += tot2;
    }
    return -1;
}

int sdp_find_attr(const uint8_t *lists, size_t n, uint16_t id, const uint8_t **el, size_t *elen)
{
    return find_depth(lists, n, id, el, elen, 0);
}

int sdp_hid_descriptor(const uint8_t *el, size_t n, const uint8_t **desc, size_t *dlen)
{
    // seq { seq { uint8 0x22, text/bytes descriptor }, ... }
    int t; const uint8_t *val; size_t vl, tot;
    if (sde_get(el, n, &t, &val, &vl, &tot) || t != 6) return -1;
    size_t o = 0;
    while (o < vl) {
        int t2; const uint8_t *v2; size_t l2, tot2;
        if (sde_get(val + o, vl - o, &t2, &v2, &l2, &tot2) || t2 != 6) return -1;
        uint32_t cls;
        int t3; const uint8_t *v3; size_t l3, tot3;
        if (sde_uint(v2, l2, &cls) == 0 && sde_get(v2, l2, &t3, &v3, &l3, &tot3) == 0) {
            int t4; const uint8_t *v4; size_t l4, tot4;
            if (cls == 0x22 && sde_get(v2 + tot3, l2 - tot3, &t4, &v4, &l4, &tot4) == 0 && t4 == 4) {
                *desc = v4; *dlen = l4;
                return 0;
            }
        }
        o += tot2;
    }
    return -1;
}
