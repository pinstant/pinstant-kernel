// test_bt_h4.c - host tests for src/kernel/bt/bt_h4.c. GPL-2.0-or-later. Agent G.
//   cc -Wall -Wextra -Werror -fsanitize=address,undefined -Isrc/kernel/bt -o /tmp/h4 test/bt_host/test_bt_h4.c src/kernel/bt/bt_h4.c && /tmp/h4
#include <stdio.h>
#include <string.h>
#include "bt_h4.h"

static int fails;
static void check(int ok, const char *what) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static int got, last_type;
static uint8_t last[H4_MAX];
static size_t last_len;
static void on_pkt(void *ctx, int t, const uint8_t *p, size_t n) { (void)ctx; got++; last_type = t; memcpy(last, p, n); last_len = n; }

int main(void)
{
    struct h4_rx r;
    h4_rx_init(&r, on_pkt, 0);
    // Command Complete for HCI_Reset: 04 0e 04 01 03 0c 00
    const uint8_t cc[] = { 0x04, 0x0e, 0x04, 0x01, 0x03, 0x0c, 0x00 };
    h4_rx_feed(&r, cc, sizeof cc);
    check(got == 1 && last_type == H4_EVT && last_len == 6 && last[0] == 0x0e && last[5] == 0, "event in one piece");
    got = 0;
    for (size_t i = 0; i < sizeof cc; i++) h4_rx_feed(&r, cc + i, 1);
    check(got == 1 && last_len == 6, "event a byte at a time");

    // ACL: handle 0x0040 PB 2, 5 bytes; then an event, in one buffer
    uint8_t two[64]; size_t k = 0;
    const uint8_t data[] = { 1, 0, 0x40, 0, 0xA1 };
    k += h4_acl(two + k, sizeof two - k, 0x40, 2, data, sizeof data);
    memcpy(two + k, cc, sizeof cc); k += sizeof cc;
    got = 0;
    h4_rx_feed(&r, two, 3); h4_rx_feed(&r, two + 3, k - 3);
    check(got == 2 && last_type == H4_EVT, "ACL then event, split mid-header");
    check(two[1] == 0x40 && two[2] == 0x20 && two[3] == 5 && two[4] == 0, "ACL header: handle | PB<<12, length");

    // garbage before a packet: resync on the next valid type byte
    got = 0;
    const uint8_t junk[] = { 0x00, 0xFF, 0x7E };
    h4_rx_feed(&r, junk, sizeof junk);
    h4_rx_feed(&r, cc, sizeof cc);
    check(got == 1 && r.bad_type == 3, "junk bytes skipped and counted");

    // too long ACL (over H4_MAX) is dropped, framing recovers
    got = 0;
    const uint8_t big[] = { 0x02, 0x40, 0x20, 0xFF, 0xFF };
    h4_rx_feed(&r, big, sizeof big);
    h4_rx_feed(&r, cc, sizeof cc);
    check(r.too_long == 1 && got == 1, "oversize ACL refused, next packet fine");

    // zero-length event body
    got = 0;
    const uint8_t z[] = { 0x04, 0x10, 0x00 };
    h4_rx_feed(&r, z, sizeof z);
    check(got == 1 && last_len == 2, "empty event body");

    // command builder: HCI_Reset = OGF 3 OCF 3 -> 0x0c03
    uint8_t c[8];
    check(h4_cmd(c, sizeof c, HCI_OP(3, 3), 0, 0) == 4 && c[0] == 1 && c[1] == 0x03 && c[2] == 0x0c && c[3] == 0, "HCI_Reset command");
    uint8_t addr[6] = { 1, 2, 3, 4, 5, 6 };
    check(h4_cmd(c, sizeof c, 0xFC01, addr, 6) == 0, "command too big for the buffer");

    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
