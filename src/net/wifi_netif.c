// wifi_netif.c - the onboard Wi-Fi as an lwIP netif (agent G; docs/wifi-design.md 4).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// src/kernel/wifi.c owns the chip; this file is only the glue to lwIP:
// it adds "w0" once the firmware is up, hands it to net.c
// (net_netif_register: hostname, DHCP, mDNS, default route), moves frames
// both ways and keeps the link state. Frames in lwIP carry ETH_PAD_SIZE (2)
// bytes in front of the Ethernet header (net.c's convention, for GENET).
#include "net.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"
#include <string.h>

#include "../kernel/wifi.h"

static struct netif wnif;
static int added;
static uint32_t rx_no_pbuf;

static err_t w_linkoutput(struct netif *n, struct pbuf *p)
{
    (void)n;
    static uint8_t frame[1536];
    int len = (int)p->tot_len - ETH_PAD_SIZE;
    if (len <= 0 || len > (int)sizeof frame) return ERR_BUF;
    pbuf_copy_partial(p, frame, (u16_t)len, ETH_PAD_SIZE);
    return wifi_tx_data(frame, (size_t)len) == 0 ? ERR_OK : ERR_MEM;   // no credit: lwIP retries
}

static err_t w_igmp_filter(struct netif *n, const ip4_addr_t *group, enum netif_mac_filter_action a)
{
    (void)n; (void)group; (void)a;           // the firmware runs with allmulti on
    return ERR_OK;
}

static err_t w_init(struct netif *n)
{
    struct wifi_status st;
    wifi_status(&st);
    n->name[0] = 'w'; n->name[1] = '0';
    n->output = etharp_output;
    n->linkoutput = w_linkoutput;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, st.mac, 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif_set_igmp_mac_filter(n, w_igmp_filter);
    return ERR_OK;
}

// wifi.c: the firmware is up (MAC known). Add the netif, link down.
void wifi_netif_attach(void)
{
    if (added) return;
    if (!netif_add(&wnif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, 0, w_init, ethernet_input)) return;
    added = 1;
    netif_set_link_down(&wnif);
    if (net_netif_register(&wnif, NET_IF_WIFI)) added = 2;   // net not up (no GENET): still usable later
}

// wifi.c: associated (and keys in, for WPA2) / lost.
void wifi_netif_link(int up)
{
    if (!added) return;
    if (up) netif_set_link_up(&wnif); else netif_set_link_down(&wnif);
}

// wifi.c: one received Ethernet frame (no pad).
void wifi_netif_input(const uint8_t *frame, size_t len)
{
    if (!added || len < 14 || len > 1600) return;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)(len + ETH_PAD_SIZE), PBUF_POOL);
    if (!p) { rx_no_pbuf++; return; }
    pbuf_take_at(p, frame, (u16_t)len, ETH_PAD_SIZE);
    if (wnif.input(p, &wnif) != ERR_OK) pbuf_free(p);
}

// net.c hooks (override its weak no-ops).
// net.c calls this from every net_poll(), so net is up by now: if the
// driver came up first (firmware ready before net_init), register here.
void wifi_poll(void)
{
    if (added == 2 && net_netif_register(&wnif, NET_IF_WIFI) == 0) added = 1;
    wifi_service();
}

int wifi_info(struct net_wifi_info *o)
{
    struct wifi_status st;
    wifi_status(&st);
    memset(o, 0, sizeof *o);
    switch (st.state) {
    case WIFI_OFF: case WIFI_NO_HW: case WIFI_NO_FIRMWARE: o->state = NET_WIFI_NONE; return -1;
    case WIFI_STARTING: o->state = NET_WIFI_OFF; break;
    case WIFI_READY: o->state = st.join_failed ? NET_WIFI_FAILED : NET_WIFI_IDLE; break;
    case WIFI_SCANNING: o->state = NET_WIFI_SCANNING; break;
    case WIFI_CONNECTING: o->state = NET_WIFI_JOINING; break;
    case WIFI_CONNECTED: o->state = NET_WIFI_CONNECTED; break;
    default: o->state = NET_WIFI_FAILED; break;
    }
    strncpy(o->ssid, st.ssid, sizeof o->ssid - 1);
    o->rssi = (int8_t)st.rssi;
    o->channel = st.channel;
    return 0;
}
