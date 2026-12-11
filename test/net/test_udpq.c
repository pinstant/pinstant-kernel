// test_udpq.c - host test of nsock's UDP receive path: deep per-socket
// queues (copied out of pbufs), batch receive, truncation, resizing, stats,
// and a 400 x 1400-byte keyframe-sized burst arriving between two drains.
//   sh test/net/run_udpq.sh <project dir>        (Linux / WSL, gcc)
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "net.h"
#include "nsock.h"
#include "../kernel/genet.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- GENET stub: frames are queued here and drained by net_rx_service ----
#define RING 2048
static uint8_t ring[RING][1536];
static int rlen[RING], rhead, rtail;
static uint8_t txb[1600];
static struct genet_stats gs;
int genet_init(uint8_t mac[6]) { static const uint8_t m[6] = { 0xdc, 0xa6, 0x32, 1, 2, 3 }; memcpy(mac, m, 6); return 0; }
int genet_link_poll(int *s, int *f) { if (s) *s = 1000; if (f) *f = 1; return 1; }
const uint8_t *genet_rx_peek(int *len) { if (rhead == rtail) return 0; *len = rlen[rhead % RING]; return ring[rhead % RING]; }
void genet_rx_release(void) { rhead++; gs.rx_frames++; }
uint8_t *genet_tx_buf(void) { return txb; }
void genet_tx_commit(int len) { (void)len; }
void genet_get_stats(struct genet_stats *s) { *s = gs; }

static uint32_t ipv4(int a, int b, int c, int d) { return PP_HTONL(LWIP_MAKEU32(a, b, c, d)); }
static const uint8_t my_mac[6] = { 0xdc, 0xa6, 0x32, 1, 2, 3 };

// Queue one UDP datagram (len bytes, first 4 = seq) for 192.168.0.10:dport.
static void frame(uint16_t dport, uint32_t seq, int len)
{
    uint8_t *f = ring[rtail % RING];
    memset(f, 0, 2);                                  // ETH_PAD_SIZE
    uint8_t *e = f + 2;
    memcpy(e, my_mac, 6);
    static const uint8_t src[6] = { 2, 0, 0, 0, 0, 7 };
    memcpy(e + 6, src, 6); e[12] = 0x08; e[13] = 0;
    uint8_t *ip = e + 14;
    int ul = 8 + len, il = 20 + ul;
    memset(ip, 0, 20);
    ip[0] = 0x45; ip[2] = (uint8_t)(il >> 8); ip[3] = (uint8_t)il; ip[8] = 64; ip[9] = 17;
    uint32_t s = ipv4(192, 168, 1, 50), d = ipv4(192, 168, 1, 90);
    memcpy(ip + 12, &s, 4); memcpy(ip + 16, &d, 4);
    uint32_t sum = 0;
    for (int i = 0; i < 20; i += 2) sum += (uint32_t)ip[i] << 8 | ip[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    sum = ~sum & 0xFFFF; ip[10] = (uint8_t)(sum >> 8); ip[11] = (uint8_t)sum;
    uint8_t *u = ip + 20;
    u[0] = 0x13; u[1] = 0x88; u[2] = (uint8_t)(dport >> 8); u[3] = (uint8_t)dport;
    u[4] = (uint8_t)(ul >> 8); u[5] = (uint8_t)ul; u[6] = u[7] = 0;
    for (int i = 0; i < len; i++) u[8 + i] = (uint8_t)(seq + (uint32_t)i);
    if (len >= 4) { u[8] = (uint8_t)(seq >> 24); u[9] = (uint8_t)(seq >> 16); u[10] = (uint8_t)(seq >> 8); u[11] = (uint8_t)seq; }
    rlen[rtail % RING] = 2 + 14 + il;
    rtail++;
}
static uint32_t seq_of(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void drain_all(void) { while (net_rx_service() > 0) ; }

int main(void)
{
    CHECK(net_init() == 0, "net_init");
    struct netif *n = netif_default;
    dhcp_stop(n);
    ip4_addr_t a, m, g;
    ip4_addr_set_u32(&a, ipv4(192, 168, 1, 90)); ip4_addr_set_u32(&m, ipv4(255, 255, 255, 0)); ip4_addr_set_u32(&g, ipv4(192, 168, 1, 1));
    netif_set_addr(n, &a, &m, &g);
    net_poll();

    int h = nsock_udp_open(47998);
    CHECK(h >= 0, "open");
    struct nsock_udp_stats st;
    nsock_udp_stats(h, &st);
    CHECK(st.depth == NSOCK_UDP_QUEUE_DEFAULT, "default depth %u", st.depth);

    // a 400 x 1400 keyframe burst between two drains: all of it queued
    for (uint32_t i = 0; i < 400; i++) frame(47998, i, 1400);
    drain_all();
    nsock_udp_stats(h, &st);
    CHECK(st.queued == 400 && st.rx_dropped == 0, "burst queued %u dropped %llu", st.queued, (unsigned long long)st.rx_dropped);

    static uint8_t bufs[64][1500];
    struct nsock_udp_msg msg[64];
    uint32_t next = 0, total = 0;
    int order_ok = 1, data_ok = 1;
    for (;;) {
        for (int i = 0; i < 64; i++) { msg[i].buf = bufs[i]; msg[i].cap = 1500; }
        long k = nsock_udp_recv_batch(h, msg, 64);
        if (k <= 0) break;
        for (long i = 0; i < k; i++) {
            if (seq_of(bufs[i]) != next) order_ok = 0;
            if (msg[i].len != 1400 || msg[i].flags || msg[i].port != 5000 || msg[i].ip_be != ipv4(192, 168, 1, 50)) data_ok = 0;
            if (bufs[i][100] != (uint8_t)(next + 100)) data_ok = 0;
            next++; total++;
        }
    }
    CHECK(total == 400 && order_ok && data_ok, "batch: %u in order %d data %d", total, order_ok, data_ok);

    // overflow: 600 into 512 -> 512 kept, 88 dropped and counted
    for (uint32_t i = 0; i < 600; i++) frame(47998, 1000 + i, 200);
    drain_all();
    nsock_udp_stats(h, &st);
    CHECK(st.queued == 512 && st.rx_dropped == 88, "overflow: %u queued %llu dropped", st.queued, (unsigned long long)st.rx_dropped);

    // resize keeps what fits (the newest); then a 1500-datagram burst fits in 2048,
    // more than the 768 lwIP pool pbufs (copy-out frees them on arrival)
    CHECK(nsock_udp_set_queue(h, 100) == 64, "resize to 100 rounds to 64");
    nsock_udp_stats(h, &st);
    CHECK(st.queued == 64 && st.rx_dropped == 88 + 448, "shrink kept %u dropped %llu", st.queued, (unsigned long long)st.rx_dropped);
    uint8_t one[1500];
    uint32_t ip; uint16_t port;
    CHECK(nsock_udp_recvfrom(h, one, sizeof one, &ip, &port) == 200 && seq_of(one) == 1000 + 512 - 64, "oldest kept is %u", seq_of(one));
    CHECK(nsock_udp_set_queue(h, 2048) == 2048, "grow");
    nsock_udp_stats(h, &st);
    CHECK(st.queued == 63, "grow kept %u", st.queued);
    while (nsock_udp_recvfrom(h, one, sizeof one, 0, 0) > 0) ;
    for (uint32_t i = 0; i < 1500; i++) { frame(47998, 5000 + i, 1400); if (i % 512 == 511) drain_all(); }
    drain_all();
    nsock_udp_stats(h, &st);
    CHECK(st.queued == 1500, "1500 burst > pbuf pool: %u queued", st.queued);
    uint32_t want = 5000, bad = 0;
    while (nsock_udp_recvfrom(h, one, sizeof one, 0, 0) > 0) if (seq_of(one) != want++) bad++;
    CHECK(bad == 0 && want == 6500, "order after grow: bad %u last %u", bad, want);

    // truncation: short buffer -> TRUNC flag, len = cap
    frame(47998, 7, 1000);
    drain_all();
    msg[0].buf = bufs[0]; msg[0].cap = 100;
    CHECK(nsock_udp_recv_batch(h, msg, 1) == 1 && msg[0].len == 100 && (msg[0].flags & NSOCK_MSG_TRUNC), "trunc len %u flags %u", msg[0].len, msg[0].flags);
    CHECK(nsock_udp_recv_batch(h, msg, 1) == 0, "empty");

    // ring indices wrap correctly over many cycles at a small depth
    nsock_udp_set_queue(h, 8);
    bad = 0;
    for (uint32_t r = 0; r < 3000; r++) {
        for (uint32_t i = 0; i < 5; i++) frame(47998, r * 5 + i, 64);
        drain_all();
        for (uint32_t i = 0; i < 5; i++) if (nsock_udp_recvfrom(h, one, sizeof one, 0, 0) != 64 || seq_of(one) != r * 5 + i) bad++;
    }
    CHECK(bad == 0, "wrap: %u bad", bad);

    CHECK(nsock_close(h) == 0, "close");
    CHECK(nsock_udp_set_queue(h, 64) < 0 && nsock_udp_recv_batch(h, msg, 1) < 0, "closed handle");

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
