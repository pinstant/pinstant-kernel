// net.h - console networking: GENET + lwIP (NO_SYS, polled) + name resolution.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Usage from the main loop:
//     net_init();                 // once; never blocks (DHCP runs in the background)
//     for (;;) { net_poll(); ...draw...; present(); }
// net_poll() is cheap (drains the RX ring, runs lwIP timers, checks the PHY a
// few times a second). Screens that stream big downloads can spend spare
// frame time in net_poll_for(us) for more throughput.
//
// IPv4 addresses are uint32_t in network byte order (as lwIP's ip4_addr_t).
#ifndef NET_NET_H
#define NET_NET_H

#include <stdint.h>

struct net_status {
    int      inited;          // net_init() succeeded (hardware present)
    int      link;            // PHY link up
    int      speed_mbps;      // 10/100/1000 when link
    int      full_duplex;
    int      has_ip;          // DHCP lease bound
    uint32_t ip, netmask, gw, dns[2];
    uint8_t  mac[6];
    uint32_t rx_frames, tx_frames, rx_errors, rx_ring_full, rx_no_pbuf;
    // --- appended (Wi-Fi, docs/wifi-design.md). ip/netmask/gw/has_ip above
    // describe the default interface (`iface`); link/speed/mac stay ethernet's.
    int      iface;           // NET_IF_ETH / NET_IF_WIFI: the default route now
    int      wifi_state;      // NET_WIFI_* (NET_WIFI_NONE when no driver)
    char     ssid[33];        // joined / joining network, "" if none
    int8_t   rssi;            // dBm, 0 = unknown
    int      channel;         // 0 = unknown
    int      wifi_has_ip;     // the Wi-Fi netif has an address
    uint32_t wifi_ip, wifi_netmask, wifi_gw;
    uint32_t eth_ip;          // ethernet's own address (0 = none)
};

// Interface kinds for net_netif_register / net_status.iface.
#define NET_IF_ETH   0
#define NET_IF_WIFI  1

// Wi-Fi states (the driver reports them through wifi_info()).
#define NET_WIFI_NONE        0   // no Wi-Fi driver / firmware
#define NET_WIFI_OFF         1   // present, powered down
#define NET_WIFI_IDLE        2   // up, not associated
#define NET_WIFI_SCANNING    3
#define NET_WIFI_JOINING     4   // associating / 4-way handshake
#define NET_WIFI_CONNECTED   5   // associated, keys installed
#define NET_WIFI_FAILED      6   // last join failed (wrong key, AP gone)

struct net_wifi_info {
    int     state;            // NET_WIFI_*
    char    ssid[33];
    int8_t  rssi;             // dBm
    int     channel;
};

// Hooks the Wi-Fi driver defines (weak no-ops in net.c until it is linked):
//   void wifi_poll(void);                       called from every net_poll()/net_poll_for()
//   int  wifi_info(struct net_wifi_info *out);  0 and filled, or -1 (no driver)
struct netif;
// Hand a second interface to net.c (call after netif_add(), before or after
// it is up): net.c sets its hostname, starts DHCP on it, joins the mDNS group
// once it has an address, answers mDNS on it, reports it in net_status and
// applies the default-route policy (ethernet whenever it has an IP, else
// Wi-Fi). The driver keeps link state (netif_set_link_up/down) and input.
// 0 ok, -1 not initialised / bad kind / slot taken.
int  net_netif_register(struct netif *n, int kind);
// 1 if ip (network order) is inside the subnet of any up interface.
int  net_is_local_subnet(uint32_t ip);

int  net_init(void);              // 0 ok, <0 no Ethernet
void net_poll(void);              // once per frame (or more)
void net_poll_for(uint32_t us);   // keep polling for up to `us` microseconds
void net_status(struct net_status *st);
uint32_t net_now_ms(void);
// Static configuration instead of DHCP (tests / fallback). Network byte order.
void net_set_static(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);        // ms since net_init's clock base (sys_now)

// Name resolution. "x.local" -> one-shot mDNS query (224.0.0.251:5353, QU);
// dotted quads parse directly; anything else -> unicast DNS (DHCP servers).
// The callback runs from net_poll() (or immediately for literals/cache hits).
// ok = 1 on success. Returns 0 if started, <0 if no free slot / bad name.
typedef void (*net_resolve_cb)(const char *name, int ok, uint32_t ip, void *arg);
int  net_resolve_async(const char *name, net_resolve_cb cb, void *arg);
// mDNS responder: answer A queries for `name` (e.g. "pinstant.local") with
// our address; "" or NULL turns it off. Only used while remote tools are on.
void net_mdns_set_hostname(const char *name);
void net_resolve_cancel(net_resolve_cb cb, void *arg);   // drop pending callbacks

// "a.b.c.d" into buf (>= 16 bytes); returns buf.
char *net_ip_str(uint32_t ip, char *buf);

int  net_rx_service(void);         // GENET RX ring -> lwIP only; returns frames moved
void net_log(const char *s);      // debug overlay + history (net_log_replay)
void net_log_replay(void);

#endif
