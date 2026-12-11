// bt_sdp.h - a minimal SDP client (docs/bt-design.md): one Service Search
// Attribute request at a time (continuation handled), and the data-element
// helpers to pull out a HID device's report descriptor (attribute 0x0206)
// and the Device ID record's vendor / product (0x0201 / 0x0202). Pure C
// (test/bt_host). GPL-2.0-or-later (this project), written from the Bluetooth Core
// spec Vol 3 Part B and the HID / Device ID profiles. Agent G.
#ifndef BT_SDP_H
#define BT_SDP_H
#include <stdint.h>
#include <stddef.h>

#define SDP_UUID_HID       0x1124
#define SDP_UUID_PNP       0x1200
#define SDP_ATTR_HID_DESC  0x0206
#define SDP_ATTR_VENDOR    0x0201
#define SDP_ATTR_PRODUCT   0x0202
#define SDP_ACC_MAX        2048

struct sdp_client {
    uint16_t tid, uuid, alo, ahi;
    uint8_t cont[17];             // continuation state: length byte + up to 16
    uint8_t acc[SDP_ACC_MAX];     // the attribute lists, across continuations
    size_t acc_n;
    int busy;
};

// Start a search: the request PDU goes to out (its length returned, 0 on error).
size_t sdp_start(struct sdp_client *c, uint16_t uuid, uint16_t alo, uint16_t ahi, uint8_t *out, size_t cap);
// A response PDU: 1 complete (acc holds the attribute lists), 0 more needed
// (the next request is in out, *outn), -1 error.
int sdp_on_pdu(struct sdp_client *c, const uint8_t *p, size_t n, uint8_t *out, size_t cap, size_t *outn);

// Data elements: header at p -> type (high 5 bits of the descriptor), the
// value and its length. 0 ok, -1 malformed / past n.
int sde_get(const uint8_t *p, size_t n, int *type, const uint8_t **val, size_t *vlen, size_t *total);
// In an attribute list (a sequence of id/value pairs, possibly a sequence of
// such sequences): find attribute id's value element. 0 found.
int sdp_find_attr(const uint8_t *lists, size_t n, uint16_t id, const uint8_t **el, size_t *elen);
// An unsigned integer element's value. 0 ok.
int sde_uint(const uint8_t *el, size_t n, uint32_t *v);
// HIDDescriptorList: the first report descriptor (class 0x22) bytes. 0 ok.
int sdp_hid_descriptor(const uint8_t *el, size_t n, const uint8_t **desc, size_t *dlen);
#endif
