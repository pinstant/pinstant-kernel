// bt_hci.h - HCI command flow (docs/bt-design.md): a queue of commands sent
// as the controller grants credits (Num_HCI_Command_Packets), each matched
// to its Command Complete / Command Status, with a timeout. Other events go
// to an event handler. Pure C (test/bt_host). GPL-2.0-or-later (this project),
// written from the Bluetooth Core spec Vol 4 Part E. Agent G.
#ifndef BT_HCI_H
#define BT_HCI_H
#include <stdint.h>
#include <stddef.h>

#define HCI_EV_CMD_COMPLETE 0x0E
#define HCI_EV_CMD_STATUS   0x0F
#define HCI_Q               16
#define HCI_PMAX            255

// status: the HCI status byte (0 = success), or -1 timed out, -2 dropped.
// ret / rlen: Command Complete return parameters after the status byte.
typedef void (*hci_done_fn)(void *ctx, uint16_t opcode, int status, const uint8_t *ret, size_t rlen);

struct hci_io {
    int  (*send)(void *ctx, const uint8_t *pkt, size_t len);    // 0 sent
    void (*event)(void *ctx, uint8_t code, const uint8_t *p, size_t len);
    void *ctx;
};

struct hci_cmd { uint16_t op; uint8_t plen; uint8_t p[HCI_PMAX]; hci_done_fn done; void *dctx; };

struct hci {
    struct hci_io io;
    struct hci_cmd q[HCI_Q];
    int qh, qn;
    int credits;                  // commands the controller takes now
    int busy;                     // a command sent, its reply not seen
    struct hci_cmd cur;
    uint64_t sent_us;
    uint32_t timeout_us;
    uint32_t timeouts, unmatched;
    uint64_t wait_since;          // the queue head has waited unsent since (0 = not waiting)
    int stall_retry;
    uint32_t stalls;              // unsent commands timed out (no credits / transport refused): status -3
};

void hci_init(struct hci *h, const struct hci_io *io);
// Queue a command: 0, or -1 queue full / too long.
int  hci_cmd(struct hci *h, uint16_t op, const void *p, uint8_t plen, hci_done_fn done, void *dctx);
// An HCI event packet (code, len, params) from the transport.
void hci_on_event(struct hci *h, const uint8_t *pkt, size_t len, uint64_t now_us);
// Send what credits allow; time out a stuck command. Call every tick.
void hci_poll(struct hci *h, uint64_t now_us);
// Drop everything queued (each gets status -2); after a controller reset.
void hci_flush(struct hci *h);
#endif
