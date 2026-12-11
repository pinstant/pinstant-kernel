// test_nettime.c - host test of src/net/nettime.c (SNTP wall clock) and
// src/lib/sntp_proto.h. No TAP device: a fake netif answers ARP, DNS and
// NTP itself, so the whole path (wait for an address -> resolve the pool
// name -> query -> check the nonce -> clock.c -> kernel wall clock) runs.
//   sh test/net/run_nettime.sh <project dir>        (Linux / WSL, gcc)
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "net.h"
#include "nettime.h"
#include "../kernel/genet.h"
#include "../lib/clock.h"
#include "../lib/sntp_proto.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- GENET stub: link down, so the fake netif below carries everything ----
static uint8_t txb[1600];
int genet_init(uint8_t mac[6]) { static const uint8_t m[6] = { 0xdc, 0xa6, 0x32, 1, 2, 3 }; memcpy(mac, m, 6); return 0; }
int genet_link_poll(int *s, int *f) { if (s) *s = 0; if (f) *f = 0; return 0; }
const uint8_t *genet_rx_peek(int *len) { (void)len; return 0; }
void genet_rx_release(void) { }
uint8_t *genet_tx_buf(void) { return txb; }
void genet_tx_commit(int len) { (void)len; }
void genet_get_stats(struct genet_stats *s) { memset(s, 0, sizeof *s); }

// ---- the kernel wall clock (storage.c on the console) ----
static int64_t wall;
static int wall_sets;
void st_set_wall_time(int64_t t) { wall = t; wall_sets++; }
int64_t st_wall_time(void) { return wall; }

// ---- fake network ----
#define T_SERVER 1796000000LL               // 2026-11-29T..Z, what the "server" says
static int ntp_mode;                        // 0 answer, 1 silent, 2 wrong nonce then answer, 3 kiss-o'-death
static int ntp_queries, dns_queries;
static uint8_t ntp_dst[4];                  // where the last SNTP query went
static char dns_names[8][64];
static uint8_t q[16][1600];
static int ql[16], nq;

static struct netif wl;
static err_t wl_linkoutput(struct netif *n, struct pbuf *p)
{
    (void)n;
    if (nq < 16) ql[nq] = pbuf_copy_partial(p, q[nq], sizeof q[0], 0), nq++;
    return ERR_OK;
}
static err_t wl_init(struct netif *n)
{
    static const uint8_t mac[6] = { 0xdc, 0xa6, 0x32, 9, 9, 9 };
    n->name[0] = 'w'; n->name[1] = 'l';
    n->output = etharp_output;
    n->linkoutput = wl_linkoutput;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, mac, 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    return ERR_OK;
}
static uint32_t ipv4(int a, int b, int c, int d) { return PP_HTONL(LWIP_MAKEU32(a, b, c, d)); }

static void inject(const uint8_t *f, int len)
{
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    pbuf_take(p, f, (u16_t)len);
    if (wl.input(p, &wl) != ERR_OK) pbuf_free(p);
}
static void ip_csum(uint8_t *ip)
{
    ip[10] = ip[11] = 0;
    uint32_t s = 0;
    for (int i = 0; i < 20; i += 2) s += (uint32_t)ip[i] << 8 | ip[i + 1];
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    s = ~s & 0xFFFF; ip[10] = (uint8_t)(s >> 8); ip[11] = (uint8_t)s;
}
static const uint8_t peer_mac[6] = { 2, 0, 0, 0, 0, 1 };

// Turn the request frame f (pad + eth + ip + udp) into a reply carrying
// payload pl/pn, in place, and inject it.
static void udp_reply(uint8_t *f, const uint8_t *pl, int pn)
{
    uint8_t *e = f + 2, *ip = e + 14, *u = ip + 20, t[4];
    memcpy(e, e + 6, 6); memcpy(e + 6, peer_mac, 6);
    memcpy(t, ip + 12, 4); memcpy(ip + 12, ip + 16, 4); memcpy(ip + 16, t, 4);
    int ul = 8 + pn, il = 20 + ul;
    ip[2] = (uint8_t)(il >> 8); ip[3] = (uint8_t)il; ip[8] = 64;
    ip_csum(ip);
    memcpy(t, u, 2); memcpy(u, u + 2, 2); memcpy(u + 2, t, 2);
    u[4] = (uint8_t)(ul >> 8); u[5] = (uint8_t)ul; u[6] = u[7] = 0;   // no UDP checksum
    memmove(u + 8, pl, (size_t)pn);
    inject(f, 2 + 14 + il);
}

static void serve(void)
{
    while (nq) {
        uint8_t f[1600];
        int len = ql[0];
        memcpy(f, q[0], (size_t)len);
        memmove(q, q + 1, sizeof q[0] * 15); memmove(ql, ql + 1, sizeof ql[0] * 15); nq--;
        uint8_t *e = f + 2;
        if (e[12] == 0x08 && e[13] == 0x06) {                 // ARP request -> reply
            uint8_t *a = e + 14, t[4];
            if (a[7] != 1) continue;
            memcpy(e, e + 6, 6); memcpy(e + 6, peer_mac, 6);
            a[7] = 2;
            memcpy(t, a + 24, 4);
            memcpy(a + 18, a + 8, 10);                        // target = the asker
            memcpy(a + 8, peer_mac, 6); memcpy(a + 14, t, 4);
            inject(f, len);
            continue;
        }
        if (e[12] != 0x08 || e[13] != 0x00 || e[14 + 9] != 17) continue;
        uint8_t *u = e + 14 + 20;
        int dport = u[2] << 8 | u[3], pn = (u[4] << 8 | u[5]) - 8;
        uint8_t *pl = u + 8, r[600];
        if (dport == 53) {                                    // DNS: answer A 10.9.0.123
            char name[64]; int k = 0, i = 12;
            while (pl[i] && k < 60) { if (k) name[k++] = '.'; memcpy(name + k, pl + i + 1, pl[i]); k += pl[i]; i += pl[i] + 1; }
            name[k] = 0;
            if (dns_queries < 8) snprintf(dns_names[dns_queries], 64, "%s", name);
            dns_queries++;
            memcpy(r, pl, (size_t)pn);
            r[2] = 0x81; r[3] = 0x80; r[7] = 1;
            static const uint8_t ans[] = { 0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 9, 0, 123 };
            memcpy(r + pn, ans, sizeof ans);
            udp_reply(f, r, pn + (int)sizeof ans);
        } else if (dport == SNTP_PORT && pn >= SNTP_PACKET_LEN) {
            ntp_queries++;
            memcpy(ntp_dst, e + 14 + 16, 4);
            if (ntp_mode == 1) continue;
            memset(r, 0, SNTP_PACKET_LEN);
            r[0] = (0 << 6) | (4 << 3) | 4; r[1] = 2;
            memcpy(r + 24, pl + 40, 8);                       // originate = our transmit
            if (ntp_mode == 3) { r[1] = 0; memcpy(r + 12, "RATE", 4); }
            sntp_put32(r + 40, (uint32_t)(T_SERVER + SNTP_UNIX_OFFSET));
            sntp_put32(r + 44, 0x80000000u);                  // .5 s
            if (ntp_mode == 2) {                              // a stray reply first
                uint8_t f2[1600], bad[SNTP_PACKET_LEN];
                memcpy(f2, f, (size_t)len); memcpy(bad, r, sizeof bad);
                bad[31] ^= 1;
                sntp_put32(bad + 40, (uint32_t)(1700000000LL + SNTP_UNIX_OFFSET));
                udp_reply(f2, bad, SNTP_PACKET_LEN);
            }
            udp_reply(f, r, SNTP_PACKET_LEN);
        }
    }
}

static void run_ms(uint32_t ms)
{
    uint32_t end = net_now_ms() + ms;
    while ((int32_t)(net_now_ms() - end) < 0) {
        net_poll();
        nettime_poll();
        serve();
        struct timespec ts = { 0, 1000000 };
        nanosleep(&ts, 0);
    }
}

static void unit_proto(void)
{
    uint8_t req[SNTP_PACKET_LEN], rep[SNTP_PACKET_LEN];
    uint64_t n = 0x0123456789abcdefull;
    sntp_build_request(req, n);
    CHECK(req[0] == 0x23, "LI0 VN4 mode3: %02x", req[0]);
    memset(rep, 0, sizeof rep);
    rep[0] = 0x24; rep[1] = 1;
    memcpy(rep + 24, req + 40, 8);
    sntp_put32(rep + 40, (uint32_t)(T_SERVER + SNTP_UNIX_OFFSET)); sntp_put32(rep + 44, 0x40000000u);
    int64_t s = 0; int ms = 0;
    CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == 0 && s == T_SERVER && ms == 250, "parse %lld %d", (long long)s, ms);
    CHECK(sntp_parse_reply(rep, 47, n, &s, &ms) == -1, "short");
    CHECK(sntp_parse_reply(rep, 48, n + 1, &s, &ms) == -2, "nonce");
    rep[0] = 0x23; CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == -1, "client mode"); rep[0] = 0x24;
    rep[0] |= 0xc0; CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == -3, "LI alarm"); rep[0] = 0x24;
    rep[1] = 0; CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == -3, "kiss-o'-death"); rep[1] = 16;
    CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == -3, "stratum 16"); rep[1] = 1;
    sntp_put32(rep + 40, (uint32_t)(1500000000LL + SNTP_UNIX_OFFSET));
    CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == -4, "before 2020");
    sntp_put32(rep + 40, 1000);                               // era 1 (after 2036-02-07)
    CHECK(sntp_parse_reply(rep, 48, n, &s, &ms) == 0 && s == 2085978496LL + 1000, "era 1: %lld", (long long)s);
}

static int failover(void)
{
    // a silent server -> after the 2 s timeout the next name is tried
    ntp_mode = 1;
    run_ms(2600);
    CHECK(ntp_queries >= 2, "retried: %d", ntp_queries);
    CHECK(dns_queries >= 2 && !strcmp(dns_names[1], "time.cloudflare.com"), "second server: %s", dns_names[1]);
    CHECK(nettime_source() == NETTIME_SRC_NONE, "nothing yet");
    ntp_mode = 3;                                   // kiss-o'-death from the third: refused
    run_ms(2000);
    CHECK(nettime_source() == NETTIME_SRC_NONE && !strcmp(dns_names[2], "time.google.com"), "refused: %s", dns_names[2]);
    int dq = dns_queries;
    ntp_mode = 1;                                   // the fourth: the router (gateway 10.9.0.1), no DNS lookup
    run_ms(2500);
    CHECK(ntp_dst[0] == 10 && ntp_dst[1] == 9 && ntp_dst[2] == 0 && ntp_dst[3] == 1 && dns_queries == dq,
          "router tried: %u.%u.%u.%u (dns %d -> %d)", ntp_dst[0], ntp_dst[1], ntp_dst[2], ntp_dst[3], dq, dns_queries);
    ntp_mode = 0;
    run_ms(16000);                                  // round backoff (4 s) then pool.ntp.org again
    CHECK(nettime_source() == NETTIME_SRC_SNTP, "synced after failures");
    printf(fails ? "FAIL (%d)\n" : "PASS (failover)\n", fails);
    return fails != 0;
}

int main(int argc, char **argv)
{
    int fo = argc > 1 && !strcmp(argv[1], "failover");
    if (!fo) unit_proto();

    CHECK(net_init() == 0, "net_init");
    netif_add(&wl, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, 0, wl_init, ethernet_input);
    CHECK(net_netif_register(&wl, NET_IF_WIFI) == 0, "register");
    netif_set_link_up(&wl);
    dhcp_stop(&wl);

    // no address yet: nothing is sent, nothing blocks
    run_ms(300);
    CHECK(dns_queries == 0 && ntp_queries == 0, "idle without an address: %d %d", dns_queries, ntp_queries);
    CHECK(clock_now_utc() < 0 && nettime_source() == NETTIME_SRC_NONE, "unknown before sync");
    CHECK(!strcmp(nettime_timezone(), "UTC"), "default timezone");

    // a program set a time (time_set_utc) -> clock.c learns it as an estimate
    wall = 1790000000;
    run_ms(20);
    CHECK(clock_source() == 1 && clock_now_utc() >= 1790000000, "estimate from the wall clock: %d", clock_source());

    // address + DNS server: pool name resolved, a stray reply ignored, the real one taken
    ip4_addr_t a, m, g, d;
    ip4_addr_set_u32(&a, ipv4(10, 9, 0, 5)); ip4_addr_set_u32(&m, ipv4(255, 255, 0, 0)); ip4_addr_set_u32(&g, ipv4(10, 9, 0, 1));
    netif_set_addr(&wl, &a, &m, &g);
    ip4_addr_set_u32(&d, ipv4(10, 9, 0, 1));
    dns_setserver(0, (ip_addr_t *)&d);
    if (fo) return failover();
    ntp_mode = 2;
    run_ms(500);
    CHECK(dns_queries >= 1 && !strcmp(dns_names[0], "pool.ntp.org"), "resolved %s (%d)", dns_names[0], dns_queries);
    CHECK(ntp_queries == 1, "one query: %d", ntp_queries);
    CHECK(nettime_source() == NETTIME_SRC_SNTP && clock_source() == 2, "synced: %d %d", nettime_source(), clock_source());
    int64_t now = clock_now_utc();
    CHECK(now == T_SERVER + 1 || now == T_SERVER, "time %lld (want %lld, rounded up from .5 s)", (long long)now, (long long)T_SERVER + 1);
    CHECK(wall == now, "kernel wall clock set: %lld", (long long)wall);
    CHECK(nettime_last_sync() == now, "last sync");

    // a program setting another time later does not override the server time
    wall = 1790000000;
    run_ms(20);
    CHECK(wall == clock_now_utc(), "server time wins over a stale set: %lld", (long long)wall);

    // no more queries until the hourly resync
    int nq0 = ntp_queries;
    run_ms(300);
    CHECK(ntp_queries == nq0, "no resync yet: %d", ntp_queries);

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
