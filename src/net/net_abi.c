// net_abi.c - the pin_abi `net` group (permission "net") on top of nsock.
// src/kernel/abi.c checks the permission and calls these with the calling
// program as `owner`. Every handle a program opens is recorded here, so it
// can only use its own handles (the shell cannot touch a suspended game's
// sockets and vice versa) and netabi_release() frees them all at teardown.
// Error numbers are PIN_E_* already (nsock shares the numbering).
// SPDX-License-Identifier: GPL-2.0-or-later


#include "net.h"
#include "net_abi.h"
#include "nsock.h"
#include "../kernel/genet.h"
#include "nettime.h"
#include "../kernel/pin_abi.h"
#include "../kernel/kernel.h"
#if USE_REMOTE
#include "remote.h"
#endif

#include <string.h>
#include "net_guard.h"
#include "../kernel/chore.h"

#define NRES 8                                // nsock's resolve handles

static const void *sock_owner[NSOCK_MAX];
static const void *res_owner[NRES];

static int own_sock(const void *o, int h) { return h >= 0 && h < NSOCK_MAX && o && sock_owner[h] == o; }
static int own_res(const void *o, int h) { return h >= 0 && h < NRES && o && res_owner[h] == o; }
static int got_sock(const void *o, int h)
{
    if (h >= 0 && h < NSOCK_MAX) sock_owner[h] = o;
    return h;
}

uint32_t netabi_flags(void)
{
    NET_GUARD;
    struct net_status s;
    net_status(&s);
    // Link/configured describe the default interface (ethernet, or Wi-Fi
    // when only Wi-Fi has an address).
    int link = s.iface == NET_IF_WIFI ? s.wifi_state == NET_WIFI_CONNECTED : s.link;
    return (link ? PIN_NET_LINK : 0) | (link && s.has_ip ? PIN_NET_CONFIGURED : 0);
}

int netabi_info(struct pin_net_info *o)
{
    NET_GUARD;
    if (!o) return PIN_E_INVAL;
    uint32_t want = o->size;
    struct pin_net_info t;
    struct net_status s;
    memset(&t, 0, sizeof t);
    net_status(&s);
    t.size = sizeof t;
    t.flags = netabi_flags();
    memcpy(t.ipv4, &s.ip, 4);                 // net_status addresses are network order
    memcpy(t.netmask, &s.netmask, 4);
    memcpy(t.gateway, &s.gw, 4);
    memcpy(t.dns, &s.dns[0], 4);
    memcpy(t.mac, s.mac, 6);
#ifdef PIN_NET_IFACE_WIFI               // Wi-Fi fields appended by ABI rc6 (proposal to 🟧E)
    t.iface = s.iface == NET_IF_WIFI ? PIN_NET_IFACE_WIFI : PIN_NET_IFACE_ETH;
    t.wifi_state = (uint32_t)s.wifi_state;
    memcpy(t.ssid, s.ssid, sizeof t.ssid);
    t.rssi_dbm = s.rssi;
    t.wifi_channel = (uint8_t)s.channel;
#endif
    if (want > sizeof t || want == 0) want = sizeof t;
    memcpy(o, &t, want);
    o->size = want;
    return 0;
}

int netabi_resolve_start(const void *o, const char *name)
{
    NET_GUARD;
    char n[256];
    if (!name) return PIN_E_INVAL;
    size_t k = 0;
    while (k < sizeof n - 1 && name[k]) { n[k] = name[k]; k++; }
    if (name[k]) return PIN_E_NAMETOOLONG;
    n[k] = 0;
    int h = nsock_resolve_start(n);
    if (h >= 0 && h < NRES) res_owner[h] = o;
    return h;
}

int netabi_resolve_result(const void *o, int h, uint32_t *ip_be)
{
    NET_GUARD;
    if (!own_res(o, h)) return PIN_E_BADF;
    int r = nsock_resolve_result(h, ip_be);
    if (r != 0) res_owner[h] = 0;             // done or failed: handle freed
    return r;
}

void netabi_resolve_cancel(const void *o, int h)
{
    NET_GUARD;
    if (!own_res(o, h)) return;
    nsock_resolve_cancel(h);
    res_owner[h] = 0;
}

int netabi_tcp_connect(const void *o, uint32_t ip_be, uint16_t port)
{
    NET_GUARD;
    return got_sock(o, nsock_tcp_connect(ip_be, port));
}

int netabi_state(const void *o, int h)
{
    NET_GUARD;
    return own_sock(o, h) ? nsock_state(h) : PIN_E_BADF;
}

int64_t netabi_send(const void *o, int h, const void *p, uint64_t n)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!p && n) return PIN_E_INVAL;
    return nsock_send(h, p, (size_t)n);
}

int64_t netabi_send_space(const void *o, int h)
{
    NET_GUARD;
    return own_sock(o, h) ? nsock_send_space(h) : PIN_E_BADF;
}

int64_t netabi_recv(const void *o, int h, void *p, uint64_t n)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!p && n) return PIN_E_INVAL;
    return nsock_recv(h, p, (size_t)n);
}

int64_t netabi_recv_avail(const void *o, int h)
{
    NET_GUARD;
    return own_sock(o, h) ? nsock_recv_avail(h) : PIN_E_BADF;
}

int netabi_close(const void *o, int h)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    sock_owner[h] = 0;
    return nsock_close(h);
}

int netabi_abort(const void *o, int h)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    sock_owner[h] = 0;
    return nsock_abort(h);
}

int netabi_udp_open(const void *o, uint16_t local_port)
{
    NET_GUARD;
    return got_sock(o, nsock_udp_open(local_port));
}

int64_t netabi_udp_sendto(const void *o, int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!p && n) return PIN_E_INVAL;
    return nsock_udp_sendto(h, ip_be, port, p, (size_t)n);
}

int64_t netabi_udp_recvfrom(const void *o, int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!p && n) return PIN_E_INVAL;
    net_rx_service();                         // a polling program drains the NIC ring itself
    return nsock_udp_recvfrom(h, p, (size_t)n, ip_be, port);
}

// --- deep queues + batch receive (proposed ABI rc6: net_udp_set_queue,
// net_udp_recv_batch, net_udp_stats; struct pin_udp_msg has the layout of
// struct nsock_udp_msg, 24 bytes) ---
_Static_assert(sizeof(struct nsock_udp_msg) == 24, "pin_udp_msg layout");

int64_t netabi_udp_set_queue(const void *o, int h, uint32_t datagrams)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    return nsock_udp_set_queue(h, datagrams);
}

int64_t netabi_udp_recv_batch(const void *o, int h, struct nsock_udp_msg *m, uint32_t n)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!m && n) return PIN_E_INVAL;
    if (n > 1024) n = 1024;
    net_rx_service();
    long r = nsock_udp_recv_batch(h, m, n);
    if (r >= 0 && (uint32_t)r < n && net_rx_service() > 0) {      // more arrived meanwhile
        long r2 = nsock_udp_recv_batch(h, m + r, n - (uint32_t)r);
        if (r2 > 0) r += r2;
    }
    return r;
}

int netabi_udp_stats(const void *o, int h, struct netabi_udp_stats *st)
{
    NET_GUARD;
    if (!own_sock(o, h)) return PIN_E_BADF;
    if (!st) return PIN_E_INVAL;
    struct nsock_udp_stats u;
    int r = nsock_udp_stats(h, &u);
    if (r) return r;
    struct genet_stats g;
    genet_get_stats(&g);
    st->rx_datagrams = u.rx_datagrams; st->rx_bytes = u.rx_bytes; st->rx_dropped = u.rx_dropped;
    st->queued = u.queued; st->depth = u.depth;
    st->nic_rx_discards = g.rx_discards;
    return 0;
}

int netabi_release(const void *o)
{
    NET_GUARD;
    int n = 0;
    if (!o) return 0;
    for (int h = 0; h < NSOCK_MAX; h++)
        if (sock_owner[h] == o) { sock_owner[h] = 0; nsock_abort(h); n++; }
    for (int h = 0; h < NRES; h++)
        if (res_owner[h] == o) { res_owner[h] = 0; nsock_resolve_cancel(h); n++; }
    return n;
}

int netabi_pump(void)
{
    if (chore_fg_skip(CH_NET)) {
        static uint32_t last_changes;
        struct chore_status st;
        chore_status_read(&st);
        if (st.net_changes == last_changes) return -1;
        last_changes = st.net_changes;
        return st.net_flags;
    }
    NET_GUARD;
    static uint32_t last = ~0u;
    net_poll();
    nettime_poll();
#if USE_REMOTE
    remote_poll_ingame(read_cntpct() + read_cntfrq() / 4000);   // 250 us while a program runs
#endif
    uint32_t f = netabi_flags();
    if (f == last) return -1;
    last = f;
    return (int)f;
}

