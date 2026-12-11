// bt_host.h - the Classic HID host core (docs/bt-design.md): connections,
// Secure Simple Pairing ("just works"; a passkey shown for keyboards), link
// keys, and per device SDP -> HID control + interrupt channels. It sits on
// bt_hci (commands, events), bt_l2cap and bt_sdp, and talks to the kernel
// only through struct bt_sink, so it can later run as its own service.
// Pure C (test/bt_host). GPL-2.0-or-later (this project), written from the Bluetooth
// Core spec (Vol 2 Part F, Vol 4 Part E) and the HID profile. Agent G.
#ifndef BT_HOST_H
#define BT_HOST_H
#include <stdint.h>
#include <stddef.h>
#include "bt_hci.h"
#include "bt_l2cap.h"
#include "bt_sdp.h"

#define BT_MAX_DEV 8

struct bt_sink {
    // link keys (bt.json): 0 found. Never logged by anyone.
    int  (*key_get)(void *ctx, const uint8_t addr[6], uint8_t key[16]);
    void (*key_put)(void *ctx, const uint8_t addr[6], const uint8_t key[16], uint8_t type);
    // a scan result (name may be empty), a passkey to show, pairing done / failed
    void (*found)(void *ctx, const uint8_t addr[6], uint32_t cls, int rssi, const char *name);
    void (*passkey)(void *ctx, const uint8_t addr[6], uint32_t passkey);
    void (*paired)(void *ctx, const uint8_t addr[6], int ok);
    // a HID device is ready (VID/PID from SDP Device ID, 0 if absent; its
    // report descriptor), its input reports (HIDP frames, 0xA1 ...), gone
    void (*hid_up)(void *ctx, int dev, uint16_t vid, uint16_t pid, const uint8_t *desc, size_t dlen);
    void (*hid_input)(void *ctx, int dev, const uint8_t *frame, size_t n);
    void (*hid_down)(void *ctx, int dev);
    void (*log)(void *ctx, const char *msg);          // public events only: no keys, no reports
    void *ctx;
};

enum { BD_FREE, BD_CONNECTING, BD_AUTH, BD_ENCRYPT, BD_SDP, BD_HID, BD_UP };
#include "bt_fail.h"   // where an attempt failed (bt_host.fail.stage)

struct bt_dev {
    int state, outgoing, known, drive_setup, encrypted, closing;
    uint64_t setup_since;
    uint8_t addr[6];
    uint16_t acl;
    struct l2_ch *sdp, *ctrl, *intr;
    uint16_t vid, pid;
    uint8_t desc[1024]; size_t dlen;
    int sdp_phase;                // 0 HID record, 1 Device ID record
};

struct bt_host {
    struct hci *hci;
    struct l2 l2;
    struct sdp_client sdp;
    struct bt_sink sink;
    struct bt_dev dev[BT_MAX_DEV];
    int acl_credits, acl_max;     // controller ACL buffers (Read_Buffer_Size), freed by event 0x13
    int pairing;                  // page/inquiry scan on, accept new devices
    int targeted_pairing;
    uint8_t pairing_addr[6];
    int scanning;                 // an inquiry is running (bt_host_scan until Inquiry Complete)
    // The last connection or pairing that failed: the device, the HCI status
    // or disconnect reason, and where it happened. fail_serial counts them.
    struct { uint8_t addr[6]; uint8_t code, stage; } fail;
    uint32_t fail_serial;
    int (*acl_out)(void *ctx, const uint8_t *pkt, size_t n);   // H4 ACL packet to the transport
    void *acl_ctx;
};

void bt_host_init(struct bt_host *b, struct hci *hci, const struct bt_sink *s,
                  int (*acl_out)(void *, const uint8_t *, size_t), void *acl_ctx);
// After the controller is up: event mask, SSP on, class of device, scan
// mode (page scan so paired pads can reconnect).
void bt_host_start(struct bt_host *b);
// HCI events the hci layer didn't consume (its event callback), ACL data.
void bt_host_event(struct bt_host *b, uint8_t code, const uint8_t *p, size_t n);
void bt_host_acl(struct bt_host *b, const uint8_t *pkt, size_t n);
// Bounded recovery of a stalled incoming HID setup, from the BT owner.
void bt_host_tick(struct bt_host *b, uint64_t now_us);   // ACL packet after the H4 type byte
// Scan for devices (inquiry, seconds) / connect and pair / disconnect.
void bt_host_scan(struct bt_host *b, int seconds);
int  bt_host_connect(struct bt_host *b, const uint8_t addr[6]);
void bt_host_disconnect(struct bt_host *b, int dev);
// Send on a device's HID channel: intr = 1 interrupt (output reports), 0 control.
int  bt_host_hid_send(struct bt_host *b, int dev, int intr, const uint8_t *p, size_t n);
#endif
