// bt_l2cap.h - L2CAP for Classic HID (docs/bt-design.md): basic-mode
// channels on an ACL link, the signalling channel (CID 1) for connect,
// configure and disconnect, in both directions (we connect to a pad; a
// paired pad connects to us). No fragmentation beyond reassembling ACL
// start/continuation fragments. Pure C (test/bt_host). GPL-2.0-or-later (this
// project), written from the Bluetooth Core spec Vol 3 Part A. Agent G.
#ifndef BT_L2CAP_H
#define BT_L2CAP_H
#include <stdint.h>
#include <stddef.h>

#define L2_PSM_SDP       0x0001
#define L2_PSM_HID_CTRL  0x0011
#define L2_PSM_HID_INTR  0x0013
#define L2_MAX_CH        24
#define L2_MTU           672      // the default; enough for HID reports and SDP
#define L2_RX_MAX        1024

enum { L2_CLOSED, L2_WAIT_CONN_RSP, L2_CONFIG, L2_OPEN, L2_WAIT_DISC };
#define L2_CONF_OUT_DONE 1        // our request answered
#define L2_CONF_IN_DONE  2        // their request answered

struct l2_ch {
    int state, conf;
    uint16_t acl, psm, lcid, rcid, rmtu;
    uint8_t ident;                // of our pending request
};

struct l2_io {
    // Send an L2CAP frame (basic header included) on an ACL link: 0 sent.
    int  (*acl_send)(void *ctx, uint16_t acl, const uint8_t *frame, size_t len);
    // A channel opened / closed (opened: both configs done), data on one.
    void (*opened)(void *ctx, struct l2_ch *c);
    void (*closed)(void *ctx, struct l2_ch *c, int reason);
    void (*data)(void *ctx, struct l2_ch *c, const uint8_t *p, size_t n);
    // An incoming connection for this PSM: accept (1) or refuse (0).
    int  (*accept)(void *ctx, uint16_t acl, uint16_t psm);
    void *ctx;
};

struct l2 {
    struct l2_io io;
    struct l2_ch ch[L2_MAX_CH];
    uint16_t next_cid;
    uint8_t next_ident;
    // ACL reassembly (one link at a time is enough for the start: pads
    // send whole reports in one fragment)
    uint8_t rx[L2_RX_MAX];
    size_t rx_have, rx_need;
    uint16_t rx_acl;
    uint32_t bad;                 // malformed frames / signals (counted)
};

void l2_init(struct l2 *l, const struct l2_io *io);
// An ACL data packet from HCI: handle+flags (LE16 as received), data.
void l2_on_acl(struct l2 *l, uint16_t hf, const uint8_t *p, size_t n);
// Open a channel to the peer: the channel, or 0 (no room / send failed).
struct l2_ch *l2_connect(struct l2 *l, uint16_t acl, uint16_t psm);
int  l2_send(struct l2 *l, struct l2_ch *c, const uint8_t *p, size_t n);
int  l2_disconnect(struct l2 *l, struct l2_ch *c);
// The ACL link went down: every channel on it closes.
void l2_link_down(struct l2 *l, uint16_t acl);
struct l2_ch *l2_find_psm(struct l2 *l, uint16_t acl, uint16_t psm);
#endif
