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
    // Bluetooth Low Energy (bt_le.c). Bonds: address type, LTK, EDIV, Rand
    // (never logged); le_bonded lists them (0 = entry i given, -1 = no more).
    int  (*le_key_get)(void *ctx, const uint8_t addr[6], uint8_t *atype, uint8_t ltk[16], uint8_t ediv[2], uint8_t rnd[8]);
    void (*le_key_put)(void *ctx, const uint8_t addr[6], uint8_t atype, const uint8_t ltk[16], const uint8_t ediv[2], const uint8_t rnd[8]);
    int  (*le_bonded)(void *ctx, int i, uint8_t addr[6], uint8_t *atype);
    // an LE advertisement / scan response (appearance, HID service listed, name may be empty)
    void (*le_found)(void *ctx, const uint8_t addr[6], uint8_t atype, unsigned appearance, int hid, const char *name);
    int  (*random)(void *ctx, uint8_t *p, size_t n);   // pairing nonces: 0 ok
};

enum { BD_FREE, BD_CONNECTING, BD_AUTH, BD_ENCRYPT, BD_SDP, BD_HID, BD_UP };
#include "bt_fail.h"   // where an attempt failed (bt_host.fail.stage)

#define BLE_MAX_CHR 24
#define BLE_TXQ     4
struct ble_chr { uint16_t val, cccd, ref, uuid; uint8_t id, type; };
struct ble {                      // an LE link (bt_le.c)
    uint8_t atype;                // the device's address type: 0 public, 1 random
    int smp, gatt, busy, idx, got_keys;
    uint8_t preq[7], pres[7], mrand[16], sconf[16];
    uint8_t ltk[16], ediv[2], rnd[8];
    uint16_t cur, hid_start, hid_end, map_h;
    struct ble_chr ch[BLE_MAX_CHR]; int nch;
    uint8_t tx[BLE_TXQ][72], txlen[BLE_TXQ], txn;   // frames waiting for a controller buffer
};

struct bt_dev {
    int state, outgoing, known, drive_setup, encrypted, closing;
    int le;                       // a Bluetooth Low Energy link (ble below)
    struct ble ble;
    uint64_t setup_since, sdp_since;   // set-up / our SDP channel started (bt_host_tick)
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
    // LE: our address (Read_BD_ADDR), the initiator (idle, accept list,
    // one device, cancelling), the scan, separate LE buffers if any.
    uint8_t le_addr[6];
    int le_init, le_scanning, le_bonds_changed, le_credits, le_max;
    uint64_t le_scan_until, le_rearm_at;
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
// Connect and pair (or reconnect a bond) with an LE HID device.
int  bt_host_connect_le(struct bt_host *b, const uint8_t addr[6], uint8_t atype);
// A bond was added or removed: rebuild the background accept list.
static inline void bt_host_le_bonds_changed(struct bt_host *b) { b->le_bonds_changed = 1; }

// ---- internal, bt_host.c <-> bt_le.c ----
struct bt_dev *bth_by_addr(struct bt_host *b, const uint8_t *a);
struct bt_dev *bth_new_dev(struct bt_host *b, const uint8_t *a);
void bth_failed(struct bt_host *b, const uint8_t *addr, int code, int stage);
void bth_say(struct bt_host *b, const char *fmt, const uint8_t *a, int v);
void ble_start(struct bt_host *b);
void ble_meta(struct bt_host *b, const uint8_t *p, size_t n);
void ble_acl(struct bt_host *b, struct bt_dev *d, const uint8_t *l2, size_t n);
void ble_encrypted(struct bt_host *b, struct bt_dev *d, int status, int on);
void ble_tick(struct bt_host *b, uint64_t now);
void ble_scan(struct bt_host *b, int on);
int  ble_cancel(struct bt_host *b, struct bt_dev *d);
void ble_c1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7],
            uint8_t iat, const uint8_t ia[6], uint8_t rat, const uint8_t ra[6], uint8_t out[16]);
void ble_s1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16]);
#endif
