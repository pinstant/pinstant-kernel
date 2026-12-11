// test_wifi_hooks.c - host test of net.c's second-netif hooks (Wi-Fi) and of
// remote_secret.h. No TAP device: GENET is a stub with a controllable link,
// the "Wi-Fi" netif is a fake whose linkoutput records frames.
//   sh test/net/run_wifi_hooks.sh <project dir>        (Linux / WSL, gcc)
// Checks: wifi_poll() runs from net_poll(); net_netif_register(); the
// default-route policy (ethernet whenever it has an IP, else Wi-Fi);
// net_status's appended Wi-Fi fields; net_is_local_subnet(); the mDNS
// responder answering on the interface the query came in on, with that
// interface's address; remote_secret_path()/name().
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "net.h"
#include "../kernel/genet.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/pbuf.h"
#include "lwip/ip4_addr.h"
#include "lwip/prot/ethernet.h"
#include "netif/ethernet.h"
#include "remote_secret.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- GENET stub ----
static int eth_link = 1;
static uint8_t txb[1600];
static int eth_tx;
int genet_init(uint8_t mac[6]) { static const uint8_t m[6] = { 0xdc, 0xa6, 0x32, 1, 2, 3 }; memcpy(mac, m, 6); return 0; }
int genet_link_poll(int *s, int *f) { if (s) *s = 1000; if (f) *f = 1; return eth_link; }
const uint8_t *genet_rx_peek(int *len) { (void)len; return 0; }
void genet_rx_release(void) { }
uint8_t *genet_tx_buf(void) { return txb; }
void genet_tx_commit(int len) { (void)len; eth_tx++; }
void genet_get_stats(struct genet_stats *s) { memset(s, 0, sizeof *s); }

// ---- Wi-Fi driver side (strong definitions override net.c's weak ones) ----
static int polls;
void wifi_poll(void) { polls++; }
int wifi_info(struct net_wifi_info *o)
{
    o->state = NET_WIFI_CONNECTED;
    snprintf(o->ssid, sizeof o->ssid, "TestNet");
    o->rssi = -52;
    o->channel = 36;
    return 0;
}

static struct netif wl;
static uint8_t wl_out[1600];
static int wl_out_len, wl_tx;
static err_t wl_linkoutput(struct netif *n, struct pbuf *p)
{
    (void)n;
    wl_out_len = pbuf_copy_partial(p, wl_out, sizeof wl_out, 0);
    wl_tx++;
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
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    return ERR_OK;
}

static uint32_t ipv4(int a, int b, int c, int d) { return PP_HTONL(LWIP_MAKEU32(a, b, c, d)); }
static void set_addr(struct netif *n, uint32_t ip, uint32_t mask, uint32_t gw)
{
    ip4_addr_t a, m, g;
    ip4_addr_set_u32(&a, ip); ip4_addr_set_u32(&m, mask); ip4_addr_set_u32(&g, gw);
    netif_set_addr(n, &a, &m, &g);
}
static struct netif *eth(void) { for (struct netif *n = netif_list; n; n = n->next) if (n->name[0] == 'e') return n; return 0; }

// An mDNS query (A pinstant.local, multicast, from port 5353) arriving on n.
static void inject_query(struct netif *n)
{
    uint8_t f[200];
    int k = 0;
    static const uint8_t dmac[6] = { 0x01, 0x00, 0x5e, 0x00, 0x00, 0xfb }, smac[6] = { 2, 0, 0, 0, 0, 7 };
    f[0] = f[1] = 0;                              // ETH_PAD_SIZE (2) in front, as GENET frames
    memcpy(f + 2, dmac, 6); memcpy(f + 8, smac, 6); f[14] = 0x08; f[15] = 0x00; k = 16;
    uint8_t dns[64];
    int d = 0;
    memset(dns, 0, 12); dns[5] = 1; d = 12;
    const char *labels[] = { "pinstant", "local" };
    for (int i = 0; i < 2; i++) { dns[d++] = (uint8_t)strlen(labels[i]); memcpy(dns + d, labels[i], strlen(labels[i])); d += (int)strlen(labels[i]); }
    dns[d++] = 0; dns[d++] = 0; dns[d++] = 1; dns[d++] = 0; dns[d++] = 1;
    int udp_len = 8 + d, ip_len = 20 + udp_len;
    uint8_t *ip = f + k;
    memset(ip, 0, 20);
    ip[0] = 0x45; ip[2] = (uint8_t)(ip_len >> 8); ip[3] = (uint8_t)ip_len; ip[8] = 255; ip[9] = 17;
    uint32_t src = ipv4(10, 9, 0, 77), dst = ipv4(224, 0, 0, 251);
    memcpy(ip + 12, &src, 4); memcpy(ip + 16, &dst, 4);
    uint32_t sum = 0;
    for (int i = 0; i < 20; i += 2) sum += (uint32_t)ip[i] << 8 | ip[i + 1];
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    sum = ~sum & 0xFFFF; ip[10] = (uint8_t)(sum >> 8); ip[11] = (uint8_t)sum;
    uint8_t *u = ip + 20;
    u[0] = 0x14; u[1] = 0xe9; u[2] = 0x14; u[3] = 0xe9; u[4] = (uint8_t)(udp_len >> 8); u[5] = (uint8_t)udp_len; u[6] = u[7] = 0;
    memcpy(u + 8, dns, (size_t)d);
    k += ip_len;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)k, PBUF_POOL);
    pbuf_take(p, f, (u16_t)k);
    if (n->input(p, n) != ERR_OK) pbuf_free(p);
}

int main(void)
{
    CHECK(net_netif_register(&wl, NET_IF_WIFI) == -1, "register before net_init must fail");
    CHECK(net_init() == 0, "net_init");
    net_poll();
    CHECK(polls == 1, "wifi_poll from net_poll: %d", polls);
    net_poll_for(2000);
    CHECK(polls > 1, "wifi_poll from net_poll_for: %d", polls);

    netif_add(&wl, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, 0, wl_init, ethernet_input);
    CHECK(net_netif_register(&wl, NET_IF_ETH) == -1, "kind ETH refused");
    CHECK(net_netif_register(&wl, NET_IF_WIFI) == 0, "register wifi");
    CHECK(net_netif_register(&wl, NET_IF_WIFI) == -1, "second wifi refused");
    CHECK(netif_is_up(&wl), "wifi netif set up");
    CHECK(!strcmp(netif_get_hostname(&wl), "pi400"), "hostname");
    netif_set_link_up(&wl);
    netif_set_link_up(eth());

    // nobody has an address: ethernet stays default
    CHECK(netif_default == eth(), "default eth with no addresses");

    // only Wi-Fi has one -> Wi-Fi
    dhcp_stop(&wl); dhcp_stop(eth());          // addresses are set by hand below
    set_addr(&wl, ipv4(10, 9, 0, 5), ipv4(255, 255, 0, 0), ipv4(10, 9, 0, 1));
    CHECK(netif_default == &wl, "default wifi when only wifi has an IP");
    struct net_status s;
    net_status(&s);
    CHECK(s.iface == NET_IF_WIFI, "status iface wifi");
    CHECK(s.ip == ipv4(10, 9, 0, 5) && s.has_ip && s.wifi_has_ip, "status ip = wifi ip");
    CHECK(s.eth_ip == 0, "eth_ip 0");
    CHECK(s.wifi_state == NET_WIFI_CONNECTED && !strcmp(s.ssid, "TestNet") && s.rssi == -52 && s.channel == 36,
          "wifi fields: %d '%s' %d %d", s.wifi_state, s.ssid, s.rssi, s.channel);

    // ethernet gets an address -> back to ethernet
    set_addr(eth(), ipv4(192, 168, 1, 90), ipv4(255, 255, 255, 0), ipv4(192, 168, 1, 1));
    CHECK(netif_default == eth(), "default eth once eth has an IP");
    net_status(&s);
    CHECK(s.iface == NET_IF_ETH && s.ip == ipv4(192, 168, 1, 90) && s.eth_ip == s.ip, "status eth");
    CHECK(s.wifi_ip == ipv4(10, 9, 0, 5), "wifi_ip kept");

    // subnets
    CHECK(net_is_local_subnet(ipv4(10, 9, 200, 1)), "wifi subnet is local");
    CHECK(net_is_local_subnet(ipv4(192, 168, 1, 200)), "eth subnet is local");
    CHECK(!net_is_local_subnet(ipv4(8, 8, 8, 8)), "internet is not local");

    // mDNS answered on the Wi-Fi netif with the Wi-Fi address
    net_mdns_set_hostname("pinstant.local");
    wl_tx = 0; eth_tx = 0;
    inject_query(&wl);
    net_poll();
    CHECK(wl_tx == 1 && eth_tx == 0, "mDNS reply out of wifi: wl %d eth %d", wl_tx, eth_tx);
    if (wl_out_len > 2 + 14 + 20 + 8) {               // 2 = ETH_PAD_SIZE
        uint32_t want = ipv4(10, 9, 0, 5);
        CHECK(!memcmp(wl_out + 2 + 14 + 12, &want, 4), "reply source = wifi ip");
        CHECK(!memcmp(wl_out + wl_out_len - 4, &want, 4), "A record = wifi ip");
    }

    // ethernet loses its address -> Wi-Fi again; link down -> still policy by address
    set_addr(eth(), 0, 0, 0);
    CHECK(netif_default == &wl, "default wifi after eth lost its IP");
    set_addr(eth(), ipv4(192, 168, 1, 90), ipv4(255, 255, 255, 0), ipv4(192, 168, 1, 1));
    CHECK(netif_default == eth(), "eth again");

    // remote_secret.h
    CHECK(remote_secret_path("system/wifi.json"), "plain");
    CHECK(remote_secret_path("/System/WIFI.JSON"), "case");
    CHECK(remote_secret_path("system\\wifi.json"), "backslash");
    CHECK(remote_secret_path("system//wifi.json.tmp"), "tmp copy");
    CHECK(remote_secret_path("system/wifi.json. . "), "trailing dots/spaces");
    CHECK(remote_secret_path("wifi.json/x"), "as a directory");
    CHECK(!remote_secret_path("system/wifi.jsonx"), "other name");
    CHECK(!remote_secret_path("system/remote.json"), "remote.json is not this rule");
    CHECK(!remote_secret_path("system/mywifi.json"), "suffix");
    CHECK(remote_secret_name("WiFi.Json"), "name");

    printf(fails ? "FAIL (%d)\n" : "PASS\n", fails);
    return fails != 0;
}
