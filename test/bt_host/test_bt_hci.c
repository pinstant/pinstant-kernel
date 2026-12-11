// test_bt_hci.c - host tests for src/kernel/bt/bt_hci.c. GPL-2.0-or-later. Agent G.
#include <stdio.h>
#include <string.h>
#include "bt_hci.h"
#include "bt_h4.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static uint8_t sent[8][300]; static size_t sent_len[8]; static int nsent, refuse;
static int tsend(void *c, const uint8_t *p, size_t n) { (void)c; if (refuse) return -1; memcpy(sent[nsent % 8], p, n); sent_len[nsent % 8] = n; nsent++; return 0; }
static int nev; static uint8_t ev_code;
static void tevent(void *c, uint8_t code, const uint8_t *p, size_t n) { (void)c; (void)p; (void)n; nev++; ev_code = code; }
static int ndone, last_status; static uint16_t last_op; static uint8_t last_ret[16]; static size_t last_rlen;
static void done(void *c, uint16_t op, int st, const uint8_t *r, size_t n)
{ (void)c; ndone++; last_op = op; last_status = st; last_rlen = n; if (n && n <= sizeof last_ret) memcpy(last_ret, r, n); }

int main(void)
{
    struct hci h;
    struct hci_io io = { tsend, tevent, 0 };
    hci_init(&h, &io);
    hci_cmd(&h, 0x0C03, 0, 0, done, 0);                       // HCI_Reset
    hci_cmd(&h, 0x1001, 0, 0, done, 0);                       // Read_Local_Version
    hci_poll(&h, 0);
    check(nsent == 1 && sent_len[0] == 4 && sent[0][1] == 0x03 && sent[0][2] == 0x0C, "first command sent");
    hci_poll(&h, 10);
    check(nsent == 1, "second waits for the reply");
    const uint8_t cc_reset[] = { 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
    hci_on_event(&h, cc_reset, sizeof cc_reset, 20);
    check(ndone == 1 && last_op == 0x0C03 && last_status == 0, "reset completed");
    hci_poll(&h, 30);
    check(nsent == 2 && sent[1][1] == 0x01 && sent[1][2] == 0x10, "next command sent after the credit");
    const uint8_t cc_ver[] = { 0x0E, 0x0C, 0x01, 0x01, 0x10, 0x00, 0x09, 0x34, 0x12, 0x09, 0x0F, 0x00, 0x55, 0x66 };
    hci_on_event(&h, cc_ver, sizeof cc_ver, 40);
    check(ndone == 2 && last_rlen == 8 && last_ret[0] == 0x09 && last_ret[7] == 0x66, "return parameters after the status");

    // Command Status (e.g. Create_Connection) with an error
    hci_cmd(&h, 0x0405, "abcdefghijklm", 13, done, 0);
    hci_poll(&h, 50);
    const uint8_t cs[] = { 0x0F, 0x04, 0x0C, 0x01, 0x05, 0x04 };
    hci_on_event(&h, cs, sizeof cs, 60);
    check(ndone == 3 && last_status == 0x0C && last_op == 0x0405, "command status error reported");

    // other events pass through
    const uint8_t conn[] = { 0x03, 0x0B, 0, 0x40, 0, 1, 2, 3, 4, 5, 6, 1, 0 };
    hci_on_event(&h, conn, sizeof conn, 70);
    check(nev == 1 && ev_code == 0x03, "Connection Complete goes to the event handler");

    // timeout
    hci_cmd(&h, 0x0C14, 0, 0, done, 0);
    hci_poll(&h, 100);
    hci_poll(&h, 100 + 2000001);
    check(ndone == 4 && last_status == -1 && h.timeouts == 1, "no reply: timed out");

    // zero credits hold the queue; a credit-only Command Complete (opcode 0) releases it
    const uint8_t zero_cred[] = { 0x0E, 0x03, 0x00, 0x00, 0x00 };
    hci_on_event(&h, zero_cred, sizeof zero_cred, 0);
    int before = nsent;
    hci_cmd(&h, 0x0C03, 0, 0, done, 0);
    hci_poll(&h, 3000000);
    check(nsent == before, "no credit: nothing sent");
    const uint8_t one_cred[] = { 0x0E, 0x03, 0x01, 0x00, 0x00 };
    hci_on_event(&h, one_cred, sizeof one_cred, 0);
    hci_poll(&h, 3000001);
    check(nsent == before + 1, "credit returned: sent");

    // transport refuses: retried next poll; flush drops with -2
    hci_on_event(&h, cc_reset, sizeof cc_reset, 0);
    refuse = 1;
    hci_cmd(&h, 0x0C03, 0, 0, done, 0);
    hci_poll(&h, 4000000);
    check(h.qn == 1, "transport busy: still queued");
    refuse = 0;
    hci_cmd(&h, 0x0C03, 0, 0, done, 0);
    int d0 = ndone;
    hci_flush(&h);
    check(ndone == d0 + 2 && last_status == -2 && h.qn == 0, "flush: queued commands dropped (-2)");

    // a stray Command Complete is counted, not matched
    hci_on_event(&h, cc_reset, sizeof cc_reset, 0);
    check(h.unmatched == 1, "unmatched reply counted");

    // A queued command that never goes out (no credits, or the transport
    // refuses it) times out instead of waiting forever (seen on the Pi).
    {
        struct hci g; struct hci_io gio = { tsend, tevent, 0 };
        hci_init(&g, &gio);
        hci_cmd(&g, 0x0C03, 0, 0, done, 0);
        hci_poll(&g, 100);
        const uint8_t cc0[] = { 0x0E, 0x04, 0x00, 0x03, 0x0C, 0x00 };   // reset done, 0 credits granted
        hci_on_event(&g, cc0, sizeof cc0, 200);
        int before = nsent, d0 = ndone;
        hci_cmd(&g, 0xFC2E, 0, 0, done, 0);
        hci_poll(&g, 300);
        hci_poll(&g, 1000000);
        check(nsent == before && ndone == d0, "no credits: the command waits");
        hci_poll(&g, 2500000);
        check(nsent == before + 1 && g.stalls == 1, "after the timeout a lost credit is assumed: sent");
        const uint8_t ccm[] = { 0x0E, 0x04, 0x01, 0x2E, 0xFC, 0x00 };
        hci_on_event(&g, ccm, sizeof ccm, 2600000);
        check(ndone == d0 + 1 && last_status == 0, "and it completes");
        refuse = 1;
        hci_cmd(&g, 0xFC4C, "x", 1, done, 0);
        hci_poll(&g, 3000000);
        hci_poll(&g, 4000000);
        check(ndone == d0 + 1, "transport refusing: waits up to the timeout");
        hci_poll(&g, 5100000);
        check(ndone == d0 + 2 && last_status == -3 && g.stalls == 2, "then it fails with -3, not forever");
        refuse = 0;
    }

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
