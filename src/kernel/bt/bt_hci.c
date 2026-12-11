// bt_hci.c - HCI command flow (see bt_hci.h). GPL-2.0-or-later. Agent G.
#include <string.h>
#include "bt_hci.h"
#include "bt_h4.h"

void hci_init(struct hci *h, const struct hci_io *io)
{
    memset(h, 0, sizeof *h);
    h->io = *io;
    h->credits = 1;                       // the spec: one command may be sent before the first event
    h->timeout_us = 2000000;
}

int hci_cmd(struct hci *h, uint16_t op, const void *p, uint8_t plen, hci_done_fn done, void *dctx)
{
    if (h->qn >= HCI_Q) return -1;
    struct hci_cmd *c = &h->q[(h->qh + h->qn) % HCI_Q];
    c->op = op; c->plen = plen; c->done = done; c->dctx = dctx;
    if (plen) memcpy(c->p, p, plen);
    h->qn++;
    return 0;
}

static void finish(struct hci *h, int status, const uint8_t *ret, size_t rlen)
{
    struct hci_cmd c = h->cur;
    h->busy = 0;
    if (c.done) c.done(c.dctx, c.op, status, ret, rlen);
}

void hci_on_event(struct hci *h, const uint8_t *pkt, size_t len, uint64_t now_us)
{
    (void)now_us;
    if (len < 2 || (size_t)pkt[1] + 2 > len) return;
    uint8_t code = pkt[0], plen = pkt[1];
    const uint8_t *p = pkt + 2;
    if (code == HCI_EV_CMD_COMPLETE && plen >= 3) {
        uint16_t op = (uint16_t)(p[1] | (p[2] << 8));
        h->credits = p[0];
        if (!op) return;                  // a credit update only
        if (!h->busy || op != h->cur.op) { h->unmatched++; return; }
        int st = plen >= 4 ? p[3] : 0;
        finish(h, st, plen > 4 ? p + 4 : 0, plen > 4 ? (size_t)plen - 4 : 0);
        return;
    }
    if (code == HCI_EV_CMD_STATUS && plen >= 4) {
        uint16_t op = (uint16_t)(p[2] | (p[3] << 8));
        h->credits = p[1];
        if (!op) return;
        if (!h->busy || op != h->cur.op) { h->unmatched++; return; }
        finish(h, p[0], 0, 0);
        return;
    }
    if (h->io.event) h->io.event(h->io.ctx, code, p, plen);
}

void hci_poll(struct hci *h, uint64_t now_us)
{
    if (h->busy && now_us - h->sent_us > h->timeout_us) {
        h->timeouts++;
        h->credits = 1;                   // assume the controller lost it
        finish(h, -1, 0, 0);
    }
    // One command in flight at a time: simple and enough for HID (the
    // controller grants 1 on the CYW43456 anyway).
    if (h->busy || !h->qn) { h->wait_since = 0; return; }
    // A queued command that can't go (no credits, or the transport refuses
    // it) times out too: first assume the credit was lost, then give up on it.
    if (!h->wait_since) h->wait_since = now_us + 1;          // stored + 1: 0 means "not waiting"
    if (now_us + 1 - h->wait_since > h->timeout_us) {
        h->wait_since = now_us + 1;
        if (h->credits < 1 && !h->stall_retry) { h->credits = 1; h->stall_retry = 1; h->stalls++; }
        else {
            struct hci_cmd c = h->q[h->qh];
            h->qh = (h->qh + 1) % HCI_Q; h->qn--;
            h->stalls++; h->stall_retry = 0;
            h->credits = 1;
            if (c.done) c.done(c.dctx, c.op, -3, 0, 0);
            return;
        }
    }
    if (h->credits < 1) return;
    struct hci_cmd *c = &h->q[h->qh];
    uint8_t pkt[4 + HCI_PMAX];
    size_t n = h4_cmd(pkt, sizeof pkt, c->op, c->p, c->plen);
    if (!n || h->io.send(h->io.ctx, pkt, n)) return;   // transport busy: next poll
    h->wait_since = 0; h->stall_retry = 0;
    h->cur = *c;
    h->qh = (h->qh + 1) % HCI_Q; h->qn--;
    h->busy = 1; h->credits--;
    h->sent_us = now_us;
}

void hci_flush(struct hci *h)
{
    while (h->qn) {
        struct hci_cmd c = h->q[h->qh];
        h->qh = (h->qh + 1) % HCI_Q; h->qn--;
        if (c.done) c.done(c.dctx, c.op, -2, 0, 0);
    }
    if (h->busy) finish(h, -2, 0, 0);
    h->credits = 1;
}
