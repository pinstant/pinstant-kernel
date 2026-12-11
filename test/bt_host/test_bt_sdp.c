// test_bt_sdp.c - host tests for src/kernel/bt/bt_sdp.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_sdp.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

// A search response body: seq { seq { 0x0201: uint16 054c, 0x0206: HIDDescriptorList, 0x0202: uint16 09cc } }
static const uint8_t desc[] = { 0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0xC0 };
static size_t lists(uint8_t *b)
{
    uint8_t inner[64]; size_t k = 0;
    inner[k++] = 0x09; inner[k++] = 0x02; inner[k++] = 0x01; inner[k++] = 0x09; inner[k++] = 0x05; inner[k++] = 0x4C;
    inner[k++] = 0x09; inner[k++] = 0x02; inner[k++] = 0x06;
    // seq { seq { uint8 0x22, text(len 7) desc } }
    inner[k++] = 0x35; inner[k++] = (uint8_t)(2 + 2 + 2 + sizeof desc);
    inner[k++] = 0x35; inner[k++] = (uint8_t)(2 + 2 + sizeof desc);
    inner[k++] = 0x08; inner[k++] = 0x22;
    inner[k++] = 0x25; inner[k++] = (uint8_t)sizeof desc;
    memcpy(inner + k, desc, sizeof desc); k += sizeof desc;
    inner[k++] = 0x09; inner[k++] = 0x02; inner[k++] = 0x02; inner[k++] = 0x09; inner[k++] = 0x09; inner[k++] = 0xCC;
    size_t n = 0;
    b[n++] = 0x35; b[n++] = (uint8_t)(2 + k);
    b[n++] = 0x35; b[n++] = (uint8_t)k;
    memcpy(b + n, inner, k);
    return n + k;
}

static size_t rsp(uint8_t *o, uint16_t tid, const uint8_t *part, size_t pn, const uint8_t *cont, uint8_t cl)
{
    size_t plen = 2 + pn + 1 + cl;
    o[0] = 0x07; o[1] = (uint8_t)(tid >> 8); o[2] = (uint8_t)tid; o[3] = (uint8_t)(plen >> 8); o[4] = (uint8_t)plen;
    o[5] = (uint8_t)(pn >> 8); o[6] = (uint8_t)pn;
    memcpy(o + 7, part, pn);
    o[7 + pn] = cl;
    if (cl) memcpy(o + 8 + pn, cont, cl);
    return 5 + plen;
}

int main(void)
{
    struct sdp_client c; memset(&c, 0, sizeof c);
    uint8_t req[64], r[256], body[128];
    size_t qn = sdp_start(&c, SDP_UUID_HID, 0x0000, 0xFFFF, req, sizeof req);
    check(qn == 20 && req[0] == 0x06 && req[8] == 0x11 && req[9] == 0x24 && req[19] == 0, "request: UUID 0x1124, full range, no continuation");
    size_t bn = lists(body);
    // in two parts with a continuation
    const uint8_t cs[] = { 0xAB, 0xCD };
    size_t outn, rn = rsp(r, c.tid, body, 10, cs, 2);
    check(sdp_on_pdu(&c, r, rn, req, sizeof req, &outn) == 0 && outn == 22 && req[19] == 2 && req[20] == 0xAB, "continuation: next request carries the state");
    rn = rsp(r, c.tid, body + 10, bn - 10, 0, 0);
    check(sdp_on_pdu(&c, r, rn, req, sizeof req, &outn) == 1 && c.acc_n == bn, "complete: lists reassembled");

    const uint8_t *el; size_t elen; uint32_t v;
    check(sdp_find_attr(c.acc, c.acc_n, SDP_ATTR_VENDOR, &el, &elen) == 0 && sde_uint(el, elen, &v) == 0 && v == 0x054C, "vendor 0x054c");
    check(sdp_find_attr(c.acc, c.acc_n, SDP_ATTR_PRODUCT, &el, &elen) == 0 && sde_uint(el, elen, &v) == 0 && v == 0x09CC, "product 0x09cc (after the descriptor)");
    const uint8_t *d; size_t dl;
    check(sdp_find_attr(c.acc, c.acc_n, SDP_ATTR_HID_DESC, &el, &elen) == 0 && sdp_hid_descriptor(el, elen, &d, &dl) == 0
          && dl == sizeof desc && !memcmp(d, desc, dl), "HID report descriptor extracted");
    check(sdp_find_attr(c.acc, c.acc_n, 0x0100, &el, &elen) == -1, "missing attribute");

    // a single record's list (no outer sequence)
    check(sdp_find_attr(body + 2, bn - 2, SDP_ATTR_PRODUCT, &el, &elen) == 0, "single attribute list");

    // errors
    sdp_start(&c, SDP_UUID_PNP, 0x0200, 0x0205, req, sizeof req);
    rn = rsp(r, (uint16_t)(c.tid + 1), body, 4, 0, 0);
    check(sdp_on_pdu(&c, r, rn, req, sizeof req, &outn) == -1, "wrong transaction id refused");
    sdp_start(&c, SDP_UUID_PNP, 0x0200, 0x0205, req, sizeof req);
    rn = rsp(r, c.tid, body, 4, 0, 0);
    r[4] = 200;                                          // parameter length past the PDU
    check(sdp_on_pdu(&c, r, rn, req, sizeof req, &outn) == -1, "truncated PDU refused");
    const uint8_t bad[] = { 0x35, 0x09, 0x09, 0x02 };
    check(sdp_find_attr(bad, sizeof bad, 1, &el, &elen) == -1, "malformed element refused");
    const uint8_t err[] = { 0x01, 0, 0, 0, 2, 0, 3 };
    sdp_start(&c, SDP_UUID_PNP, 0, 0xFFFF, req, sizeof req);
    uint8_t e2[sizeof err]; memcpy(e2, err, sizeof err); e2[1] = (uint8_t)(c.tid >> 8); e2[2] = (uint8_t)c.tid;
    check(sdp_on_pdu(&c, e2, sizeof e2, req, sizeof req, &outn) == -1 && !c.busy, "error PDU ends the search");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
