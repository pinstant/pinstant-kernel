// bt_h4.c - HCI UART (H4) framing (see bt_h4.h). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "bt_h4.h"

void h4_rx_init(struct h4_rx *r, h4_packet_fn fn, void *ctx)
{
    memset(r, 0, sizeof *r);
    r->fn = fn; r->ctx = ctx;
}

// Header sizes after the type byte, and where the length sits in it.
static size_t hdr_len(int t) { return t == H4_EVT ? 2 : t == H4_ACL ? 4 : t == H4_SCO ? 3 : 0; }
static size_t body_len(int t, const uint8_t *h)
{
    if (t == H4_EVT) return h[1];
    if (t == H4_ACL) return (size_t)h[2] | ((size_t)h[3] << 8);
    return h[2];                                       // SCO
}

void h4_rx_feed(struct h4_rx *r, const uint8_t *p, size_t n)
{
    while (n) {
        if (!r->type) {
            uint8_t t = *p++; n--;
            if (t != H4_EVT && t != H4_ACL && t != H4_SCO) { r->bad_type++; continue; }
            r->type = t; r->have = 0; r->need = hdr_len(t);
            continue;
        }
        size_t take = r->need - r->have;
        if (take > n) take = n;
        memcpy(r->buf + r->have, p, take);
        r->have += take; p += take; n -= take;
        if (r->have < r->need) continue;
        size_t h = hdr_len(r->type);
        if (r->need == h) {                            // header complete: now the body
            size_t b = body_len(r->type, r->buf);
            if (h + b > sizeof r->buf) { r->too_long++; r->type = 0; continue; }
            r->need = h + b;
            if (b) continue;
        }
        if (r->fn) r->fn(r->ctx, r->type, r->buf, r->have);
        r->type = 0;
    }
}

size_t h4_cmd(uint8_t *out, size_t cap, uint16_t opcode, const void *params, uint8_t plen)
{
    if (cap < 4u + plen) return 0;
    out[0] = H4_CMD; out[1] = (uint8_t)opcode; out[2] = (uint8_t)(opcode >> 8); out[3] = plen;
    if (plen) memcpy(out + 4, params, plen);
    return 4u + plen;
}

size_t h4_acl(uint8_t *out, size_t cap, uint16_t handle, uint8_t pb, const void *data, uint16_t len)
{
    if (cap < 5u + len) return 0;
    uint16_t hf = (uint16_t)((handle & 0x0FFF) | ((pb & 3) << 12));
    out[0] = H4_ACL; out[1] = (uint8_t)hf; out[2] = (uint8_t)(hf >> 8);
    out[3] = (uint8_t)len; out[4] = (uint8_t)(len >> 8);
    if (len) memcpy(out + 5, data, len);
    return 5u + len;
}
