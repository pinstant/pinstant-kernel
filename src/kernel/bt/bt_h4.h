// bt_h4.h - HCI UART (H4) framing for the Bluetooth host stack
// (docs/bt-design.md): splits the byte stream from the controller into
// event / ACL / SCO packets, and builds command / ACL packets to send.
// Pure C, no kernel includes (host-tested in test/bt_host). GPL-2.0-or-later (this
// project), written from the Bluetooth Core spec Vol 4 Part A. Agent G.
#ifndef BT_H4_H
#define BT_H4_H
#include <stdint.h>
#include <stddef.h>

enum { H4_CMD = 1, H4_ACL = 2, H4_SCO = 3, H4_EVT = 4 };

#define H4_MAX 1100               // ACL: 4-byte header + up to 1021 (the CYW43456 reports 1021)

typedef void (*h4_packet_fn)(void *ctx, int type, const uint8_t *pkt, size_t len);

struct h4_rx {
    uint8_t buf[H4_MAX];
    size_t have, need;            // bytes in buf (after the type byte); total wanted
    int type;                     // 0 = waiting for a type byte
    uint32_t bad_type, too_long;  // resyncs (counted, never logged per byte)
    h4_packet_fn fn;
    void *ctx;
};

void h4_rx_init(struct h4_rx *r, h4_packet_fn fn, void *ctx);
// Feed bytes as they arrive (any split): complete packets go to fn, with
// their header (event: code, len, params; ACL: handle+flags, len, data).
void h4_rx_feed(struct h4_rx *r, const uint8_t *p, size_t n);

// Build an HCI command packet (type byte, opcode, len, params) into out.
// Returns its length, or 0 if it doesn't fit.
size_t h4_cmd(uint8_t *out, size_t cap, uint16_t opcode, const void *params, uint8_t plen);
// Build an ACL packet (type, handle | PB | BC flags, len, data). 0 if it doesn't fit.
size_t h4_acl(uint8_t *out, size_t cap, uint16_t handle, uint8_t pb, const void *data, uint16_t len);

#define HCI_OP(ogf, ocf) ((uint16_t)(((ogf) << 10) | (ocf)))
#endif
