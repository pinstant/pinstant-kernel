// net.c - lwIP glue for the GENET driver, polled main-loop networking, and a
// small one-shot mDNS resolver for ".local" names.
// SPDX-License-Identifier: GPL-2.0-or-later


#include "net.h"
#include "../kernel/genet.h"
#ifdef NET_HOST
#include "net_host.h"          // host test harness (test/net): timer + log shims
#else
#include "../kernel/kernel.h"
#include "../kernel/dbg.h"
#endif

#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/udp.h"
#include "lwip/igmp.h"
#include "lwip/timeouts.h"
#include "lwip/pbuf.h"
#include "netif/ethernet.h"

#include "../lib/clock.h"
#include <string.h>
#include "net_guard.h"
#ifdef NET_HOST
#define chore_fg_skip(x) 0
#define CH_NET 2
#else
#include "../kernel/chore.h"
#endif
#include <stdio.h>

// ---------------------------------------------------------------- platform --
static uint64_t t_base;
static uint32_t ticks_per_ms;

uint32_t sys_now(void)
{
    return (uint32_t)((read_cntpct() - t_base) / ticks_per_ms);
}
uint32_t net_now_ms(void) { return sys_now(); }
static uint64_t uptime_ms(void) { return read_cntpct() / ticks_per_ms; }

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;
uint32_t net_rand(void)
{
    uint64_t x = rng_state ^ read_cntpct();
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng_state = x;
    return (uint32_t)(x >> 16);
}

void net_platform_assert(const char *msg, const char *file, int line)
{
    char b[96];
    snprintf(b, sizeof b, "lwip assert %s:%d", file, line);
    net_log(b);
    net_log(msg);
#ifdef NET_HOST
    __builtin_trap();
#else
    for (;;) __asm__ volatile("wfe");     // the dev watchdog reboots
#endif
}

char *net_ip_str(uint32_t ip, char *buf)
{
    snprintf(buf, 16, "%u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
    return buf;
}

// Net log: to the overlay, and kept so test builds can replay it.
#define NLOG_N 14
static char nlog[NLOG_N][80];
static int nlog_n;
void net_log(const char *s)
{
    if (nlog_n < NLOG_N) { snprintf(nlog[nlog_n], sizeof nlog[0], "%s", s); nlog_n++; }
    else { for (int i = 1; i < NLOG_N; i++) memcpy(nlog[i - 1], nlog[i], sizeof nlog[0]);
           snprintf(nlog[NLOG_N - 1], sizeof nlog[0], "%s", s); }
    dbg_log(s);
}
void net_log_replay(void)
{
    for (int i = 0; i < nlog_n; i++) dbg_log(nlog[i]);
}

// ------------------------------------------------------------------ netif --
static struct netif nif;
static struct netif *wifi_nif;      // net_netif_register(..., NET_IF_WIFI)
static int ready;
static uint8_t mac[6];
static uint32_t rx_no_pbuf;
static uint32_t t_link_check;
static int static_ip;

static err_t genet_linkoutput(struct netif *n, struct pbuf *p)
{
    (void)n;
    uint8_t *buf = genet_tx_buf();
    if (!buf) {
        // Ring full: give the MAC a moment (it drains at line rate).
        uint64_t d = deadline_ms(2);
        while (!(buf = genet_tx_buf()))
            if (expired(d)) return ERR_MEM;
    }
    int len = (int)p->tot_len - ETH_PAD_SIZE;
    if (len > 1518) return ERR_BUF;
    pbuf_copy_partial(p, buf, (u16_t)len, ETH_PAD_SIZE);
    genet_tx_commit(len);
    return ERR_OK;
}

static err_t igmp_filter(struct netif *n, const ip4_addr_t *group, enum netif_mac_filter_action a)
{
    // The GENET filter is programmed once in genet_init (broadcast, our MAC,
    // mDNS group); nothing else is joined.
    (void)n; (void)group; (void)a;
    return ERR_OK;
}

static err_t nif_init(struct netif *n)
{
    n->name[0] = 'e'; n->name[1] = '0';
    n->output = etharp_output;
    n->linkoutput = genet_linkoutput;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    memcpy(n->hwaddr, mac, 6);
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif_set_igmp_mac_filter(n, igmp_filter);
    return ERR_OK;
}

// ------------------------------------------------------------ Wi-Fi hooks --
__attribute__((weak)) void wifi_poll(void) { }
__attribute__((weak)) int wifi_info(struct net_wifi_info *o) { (void)o; return -1; }

static int has_addr(struct netif *n)
{
    return n && netif_is_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n));
}

// Default route: ethernet whenever it has an address, else Wi-Fi if it has
// one, else ethernet (so DHCP/ARP keep their usual home).
static void route_policy(void)
{
    if (!ready) return;
    struct netif *want = has_addr(&nif) || !has_addr(wifi_nif) ? &nif : wifi_nif;
    if (netif_default != want) {
        netif_set_default(want);
        net_log(want == &nif ? "net: default route: ethernet" : "net: default route: wifi");
    }
}

static void status_cb(struct netif *n)
{
    char b[16];
    if (!ip4_addr_isany_val(*netif_ip4_addr(n))) {
        { char l[48]; snprintf(l, sizeof l, "net: %c%c ip %s", n->name[0], n->name[1],
                               net_ip_str(ip4_addr_get_u32(netif_ip4_addr(n)), b)); net_log(l); }
        static const ip4_addr_t mdns_group = { PP_HTONL(0xE00000FBUL) };
        igmp_joingroup_netif(n, &mdns_group);
    }
    route_policy();
}

static void link_cb(struct netif *n)
{
    (void)n;
    route_policy();
}

int net_netif_register(struct netif *n, int kind)
{
    NET_GUARD;
    if (!ready || !n || n == &nif || kind != NET_IF_WIFI || wifi_nif) return -1;
    wifi_nif = n;
    netif_set_hostname(n, "pi400");
    netif_set_status_callback(n, status_cb);
    netif_set_link_callback(n, link_cb);
    if (!netif_is_up(n)) netif_set_up(n);
    if (!ip4_addr_isany_val(*netif_ip4_addr(n))) status_cb(n);   // static address already
    else dhcp_start(n);                                          // waits for link by itself
    net_log("net: wifi netif registered");
    route_policy();
    return 0;
}

int net_is_local_subnet(uint32_t ip)
{
    NET_GUARD;
    struct netif *list[2] = { &nif, wifi_nif };
    for (int i = 0; i < 2; i++) {
        struct netif *n = list[i];
        if (!has_addr(n)) continue;
        uint32_t a = ip4_addr_get_u32(netif_ip4_addr(n)), m = ip4_addr_get_u32(netif_ip4_netmask(n));
        if (m && (ip & m) == (a & m)) return 1;
    }
    return 0;
}

int net_init(void)
{
    NET_GUARD;
    if (ready) return 0;
    ticks_per_ms = read_cntfrq() / 1000;
    t_base = read_cntpct();
    clock_set_uptime_source(uptime_ms);
    int r = genet_init(mac);
    if (r) { char l[40]; snprintf(l, sizeof l, "net: genet_init failed %d", r); net_log(l); return -1; }
    rng_state ^= ((uint64_t)mac[3] << 40) | ((uint64_t)mac[4] << 32) | mac[5];
    {
        char b[48];
        snprintf(b, sizeof b, "net: mac %02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        net_log(b);
    }
    lwip_init();
    netif_add(&nif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, 0, nif_init, ethernet_input);
    netif_set_hostname(&nif, "pi400");
    netif_set_default(&nif);
    netif_set_status_callback(&nif, status_cb);
    netif_set_link_callback(&nif, link_cb);
    netif_set_up(&nif);
    dhcp_start(&nif);           // waits for link by itself
    ready = 1;
    t_link_check = sys_now() - 1000;
    return 0;
}

void net_set_static(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns)
{
    NET_GUARD;
    if (!ready) return;
    dhcp_stop(&nif);
    ip4_addr_t a, m, g;
    ip4_addr_set_u32(&a, ip); ip4_addr_set_u32(&m, mask); ip4_addr_set_u32(&g, gw);
    netif_set_addr(&nif, &a, &m, &g);
    if (dns) { ip_addr_t d; ip_addr_set_ip4_u32_val(d, dns); dns_setserver(0, &d); }
    static_ip = 1;
}

static int rx_drain(int max)
{
    int n = 0, len;
    const uint8_t *f;
    while (n < max && (f = genet_rx_peek(&len))) {
        struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
        if (p) {
            pbuf_take(p, f, (u16_t)len);
            genet_rx_release();
            if (nif.input(p, &nif) != ERR_OK) pbuf_free(p);
        } else {
            rx_no_pbuf++;
            genet_rx_release();
        }
        n++;
    }
    return n;
}

static void link_check(void)
{
    uint32_t now = sys_now();
    if ((uint32_t)(now - t_link_check) < 250) return;
    t_link_check = now;
    int speed, full;
    int up = genet_link_poll(&speed, &full);
    if (up && !netif_is_link_up(&nif)) {
        char b[40];
        snprintf(b, sizeof b, "net: link up %d Mb/s %s", speed, full ? "full" : "half");
        net_log(b);
        netif_set_link_up(&nif);
    } else if (!up && netif_is_link_up(&nif)) {
        net_log("net: link down");
        netif_set_link_down(&nif);
    }
}

// Just move received frames from the GENET ring into lwIP (no timers):
// cheap enough to call from every UDP receive call a program makes, so a
// program that polls its sockets drains the ring far more often than once
// per frame.
int net_rx_service(void)
{
    if (chore_fg_skip(CH_NET)) return 0;
    NET_GUARD;
    if (!ready) return 0;
    return rx_drain(256);
}

void net_poll(void)
{
    if (chore_fg_skip(CH_NET)) return;
    NET_GUARD;
    if (!ready) return;
    link_check();
    rx_drain(512);
    wifi_poll();
    sys_check_timeouts();
}

void net_poll_for(uint32_t us)
{
    if (chore_fg_skip(CH_NET)) return;
    NET_GUARD;
    if (!ready) return;
    uint64_t end = read_cntpct() + (uint64_t)read_cntfrq() * us / 1000000;
    link_check();
    do {
        int got = rx_drain(64);
        wifi_poll();
        if (!got) {
            sys_check_timeouts();
            // nothing waiting: spin briefly on the ring
        }
    } while (read_cntpct() < end);
    sys_check_timeouts();
}

void net_status(struct net_status *st)
{
    NET_GUARD;
    memset(st, 0, sizeof *st);
    st->inited = ready;
    if (!ready) return;
    memcpy(st->mac, mac, 6);
    int speed = 0, full = 0;
    st->link = netif_is_link_up(&nif);
    if (st->link) genet_link_poll(&speed, &full);
    st->speed_mbps = speed; st->full_duplex = full;
    st->eth_ip = has_addr(&nif) ? ip4_addr_get_u32(netif_ip4_addr(&nif)) : 0;
    if (wifi_nif) {
        st->wifi_has_ip = has_addr(wifi_nif);
        st->wifi_ip = ip4_addr_get_u32(netif_ip4_addr(wifi_nif));
        st->wifi_netmask = ip4_addr_get_u32(netif_ip4_netmask(wifi_nif));
        st->wifi_gw = ip4_addr_get_u32(netif_ip4_gw(wifi_nif));
    }
    struct netif *d = netif_default == wifi_nif && wifi_nif ? wifi_nif : &nif;
    st->iface = d == &nif ? NET_IF_ETH : NET_IF_WIFI;
    st->has_ip = d == &nif ? (static_ip ? has_addr(&nif) : dhcp_supplied_address(&nif)) : st->wifi_has_ip;
    st->ip = ip4_addr_get_u32(netif_ip4_addr(d));
    st->netmask = ip4_addr_get_u32(netif_ip4_netmask(d));
    st->gw = ip4_addr_get_u32(netif_ip4_gw(d));
    struct net_wifi_info wi;
    memset(&wi, 0, sizeof wi);
    if (wifi_info(&wi) == 0) {
        st->wifi_state = wi.state;
        memcpy(st->ssid, wi.ssid, sizeof st->ssid);
        st->ssid[sizeof st->ssid - 1] = 0;
        st->rssi = wi.rssi;
        st->channel = wi.channel;
    }
    for (int i = 0; i < 2; i++) {
        const ip_addr_t *d = dns_getserver((u8_t)i);
        st->dns[i] = d ? ip4_addr_get_u32(ip_2_ip4(d)) : 0;
    }
    struct genet_stats gs;
    genet_get_stats(&gs);
    st->rx_frames = gs.rx_frames; st->tx_frames = gs.tx_frames;
    st->rx_errors = gs.rx_errors; st->rx_ring_full = gs.rx_dropped_ring;
    st->rx_no_pbuf = rx_no_pbuf;
}

// ------------------------------------------------------------- resolution --
#define NRES 6
struct res {
    int used, mdns;
    char name[DNS_MAX_NAME_LENGTH];
    net_resolve_cb cb;
    void *arg;
    uint16_t qid;
    uint32_t t_start, t_next;
    int sends;
};
static struct res res[NRES];
static struct udp_pcb *mdns_q, *mdns_l;   // query socket (ephemeral port), listener (5353)
static int mdns_timer_on;

static void res_finish(struct res *r, int ok, uint32_t ip)
{
    net_resolve_cb cb = r->cb;
    void *arg = r->arg;
    char name[DNS_MAX_NAME_LENGTH];
    memcpy(name, r->name, sizeof name);
    r->used = 0;
    if (cb) cb(name, ok, ip, arg);
}

// Encode "a.b.local" as DNS labels; returns bytes written or -1.
static int put_name(uint8_t *o, int cap, const char *name)
{
    int n = 0;
    while (*name) {
        const char *dot = strchr(name, '.');
        int l = dot ? (int)(dot - name) : (int)strlen(name);
        if (l == 0 || l > 63 || n + l + 2 > cap) return -1;
        o[n++] = (uint8_t)l;
        memcpy(o + n, name, (size_t)l); n += l;
        name += l;
        if (*name == '.') name++;
    }
    o[n++] = 0;
    return n;
}

// Decode a (possibly compressed) name at *off into out ("a.b.local").
static int get_name(const uint8_t *m, int len, int *off, char *out, int cap)
{
    int o = *off, jumped = 0, hops = 0, n = 0;
    for (;;) {
        if (o >= len) return -1;
        uint8_t l = m[o];
        if ((l & 0xC0) == 0xC0) {
            if (o + 1 >= len || ++hops > 16) return -1;
            if (!jumped) *off = o + 2;
            o = ((l & 0x3F) << 8) | m[o + 1];
            jumped = 1;
            continue;
        }
        if (l == 0) { if (!jumped) *off = o + 1; break; }
        if (o + 1 + l > len || n + l + 1 >= cap) return -1;
        if (n) out[n++] = '.';
        memcpy(out + n, m + o + 1, l); n += l;
        o += 1 + l;
    }
    out[n] = 0;
    return 0;
}

static void mdns_send(struct res *r)
{
    uint8_t q[12 + DNS_MAX_NAME_LENGTH + 6];
    memset(q, 0, 12);
    q[0] = (uint8_t)(r->qid >> 8); q[1] = (uint8_t)r->qid;
    q[5] = 1;                                   // QDCOUNT = 1
    int n = put_name(q + 12, DNS_MAX_NAME_LENGTH + 1, r->name);
    if (n < 0) return;
    n += 12;
    q[n++] = 0; q[n++] = 1;                     // QTYPE A
    q[n++] = 0x80; q[n++] = 1;                  // QU bit | class IN
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
    if (!p) return;
    pbuf_take(p, q, (u16_t)n);
    ip_addr_t dst;
    IP_ADDR4(&dst, 224, 0, 0, 251);
    udp_sendto(mdns_q, p, &dst, 5353);
    pbuf_free(p);
    r->sends++;
}

// mDNS responder: answers A queries for one host name (net_mdns_set_hostname),
// nothing else. Legacy unicast / QU questions get a unicast reply, the rest a
// multicast one, as RFC 6762 asks.
static char mdns_host[64];

static void mdns_answer(const uint8_t *m, int len, const ip_addr_t *addr, u16_t port, struct netif *in)
{
    int qd = m[4] << 8 | m[5], off = 12;
    char nm[DNS_MAX_NAME_LENGTH];
    for (int i = 0; i < qd; i++) {
        int qoff = off;
        if (get_name(m, len, &off, nm, sizeof nm) || off + 4 > len) return;
        int type = m[off] << 8 | m[off + 1], cls = m[off + 2] << 8 | m[off + 3];
        off += 4;
        if (strcasecmp(nm, mdns_host) || (type != 1 && type != 255) || (cls & 0x7FFF) != 1) continue;
        if (!in) in = &nif;
        if (!has_addr(in)) return;
        int legacy = port != 5353, unicast = legacy || (cls & 0x8000);
        uint8_t r[12 + 2 * (DNS_MAX_NAME_LENGTH + 2) + 20];
        memset(r, 0, 12);
        if (legacy) { r[0] = m[0]; r[1] = m[1]; }
        r[2] = 0x84;                                 // response, authoritative
        int n = 12;
        if (legacy) {                                // echo the question
            r[5] = 1;
            int k = put_name(r + n, DNS_MAX_NAME_LENGTH + 1, nm);
            if (k < 0) return;
            n += k; r[n++] = 0; r[n++] = 1; r[n++] = 0; r[n++] = 1;
        }
        (void)qoff;
        r[7] = 1;                                    // ANCOUNT
        int k = put_name(r + n, DNS_MAX_NAME_LENGTH + 1, mdns_host);
        if (k < 0) return;
        n += k;
        r[n++] = 0; r[n++] = 1;                      // A
        r[n++] = legacy ? 0x00 : 0x80; r[n++] = 1;   // IN (+ cache flush)
        r[n++] = 0; r[n++] = 0; r[n++] = 0; r[n++] = legacy ? 10 : 120;
        r[n++] = 0; r[n++] = 4;
        memcpy(r + n, &netif_ip4_addr(in)->addr, 4); n += 4;
        struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
        if (!p) return;
        pbuf_take(p, r, (u16_t)n);
        ip_addr_t dst;
        if (unicast) ip_addr_copy(dst, *addr); else IP_ADDR4(&dst, 224, 0, 0, 251);
        udp_sendto_if(mdns_l, p, &dst, unicast && legacy ? port : 5353, in);   // out where it came in
        pbuf_free(p);
        return;
    }
}

static int mdns_open(void);

void net_mdns_set_hostname(const char *name)
{
    NET_GUARD;
    size_t k = 0;
    while (name && name[k] && k < sizeof mdns_host - 1) { mdns_host[k] = name[k]; k++; }
    mdns_host[k] = 0;
    if (k) mdns_open();
}

static void mdns_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    struct netif *in = ip_current_input_netif();
    uint8_t m[1500];
    int len = pbuf_copy_partial(p, m, sizeof m, 0);
    pbuf_free(p);
    if (len < 12) return;
    if (!(m[2] & 0x80)) {                       // a query
        if (mdns_host[0] && pcb == mdns_l && !(m[2] & 0x78)) mdns_answer(m, len, addr, port, in);
        return;
    }
    int qd = m[4] << 8 | m[5];
    int an = (m[6] << 8 | m[7]) + (m[8] << 8 | m[9]) + (m[10] << 8 | m[11]);
    int off = 12;
    char nm[DNS_MAX_NAME_LENGTH];
    for (int i = 0; i < qd; i++) {
        if (get_name(m, len, &off, nm, sizeof nm)) return;
        off += 4;
    }
    for (int i = 0; i < an; i++) {
        if (get_name(m, len, &off, nm, sizeof nm) || off + 10 > len) return;
        int type = m[off] << 8 | m[off + 1];
        int cls = (m[off + 2] << 8 | m[off + 3]) & 0x7FFF;
        int rdl = m[off + 8] << 8 | m[off + 9];
        off += 10;
        if (off + rdl > len) return;
        if (type == 1 && cls == 1 && rdl == 4) {
            uint32_t ip = (uint32_t)m[off] | (uint32_t)m[off + 1] << 8 |
                          (uint32_t)m[off + 2] << 16 | (uint32_t)m[off + 3] << 24;
            for (int k = 0; k < NRES; k++)
                if (res[k].used && res[k].mdns && !strcasecmp(res[k].name, nm))
                    res_finish(&res[k], 1, ip);
        }
        off += rdl;
    }
}

static void mdns_tick(void *arg)
{
    (void)arg;
    uint32_t now = sys_now();
    int any = 0;
    for (int k = 0; k < NRES; k++) {
        struct res *r = &res[k];
        if (!r->used || !r->mdns) continue;
        if ((uint32_t)(now - r->t_start) >= 3000) { res_finish(r, 0, 0); continue; }
        any = 1;
        if ((int32_t)(now - r->t_next) >= 0) {
            mdns_send(r);
            r->t_next = now + (r->sends == 1 ? 250u : r->sends == 2 ? 750u : 1000u);
        }
    }
    mdns_timer_on = any;
    if (any) sys_timeout(50, mdns_tick, 0);
}

static int mdns_open(void)
{
    if (mdns_q) return 0;
    mdns_q = udp_new();
    mdns_l = udp_new();
    if (!mdns_q || !mdns_l) return -1;
    udp_bind(mdns_q, IP4_ADDR_ANY, 0);              // ephemeral -> legacy unicast replies
    udp_recv(mdns_q, mdns_recv, 0);
    ip_set_option(mdns_l, SOF_REUSEADDR);
    udp_bind(mdns_l, IP4_ADDR_ANY, 5353);           // multicast answers (listen only)
    udp_recv(mdns_l, mdns_recv, 0);
    udp_set_multicast_ttl(mdns_q, 255);
    return 0;
}

static void dns_found(const char *name, const ip_addr_t *ip, void *arg)
{
    (void)name;
    struct res *r = (struct res *)arg;
    if (!r->used) return;
    res_finish(r, ip != 0, ip ? ip4_addr_get_u32(ip_2_ip4(ip)) : 0);
}

static int ends_with_local(const char *s)
{
    size_t n = strlen(s);
    if (n && s[n - 1] == '.') n--;                  // trailing dot
    return n > 6 && !strncasecmp(s + n - 6, ".local", 6);
}

int net_resolve_async(const char *name, net_resolve_cb cb, void *arg)
{
    NET_GUARD;
    if (!ready || !name || !*name || strlen(name) >= DNS_MAX_NAME_LENGTH) return -1;
    ip4_addr_t lit;
    if (ip4addr_aton(name, &lit)) { cb(name, 1, ip4_addr_get_u32(&lit), arg); return 0; }
    struct res *r = 0;
    for (int k = 0; k < NRES; k++) if (!res[k].used) { r = &res[k]; break; }
    if (!r) return -2;
    memset(r, 0, sizeof *r);
    strcpy(r->name, name);
    size_t nl = strlen(r->name);
    if (r->name[nl - 1] == '.') r->name[nl - 1] = 0;
    r->cb = cb; r->arg = arg; r->used = 1;
    r->t_start = sys_now();
    if (ends_with_local(name)) {
        if (mdns_open()) { r->used = 0; return -3; }
        r->mdns = 1;
        r->qid = (uint16_t)net_rand();
        r->t_next = r->t_start;
        if (!mdns_timer_on) { mdns_timer_on = 1; sys_timeout(0, mdns_tick, 0); }
        return 0;
    }
    ip_addr_t a;
    err_t e = dns_gethostbyname(r->name, &a, dns_found, r);
    if (e == ERR_OK) { res_finish(r, 1, ip4_addr_get_u32(ip_2_ip4(&a))); return 0; }
    if (e == ERR_INPROGRESS) return 0;
    r->used = 0;
    return -4;
}

void net_resolve_cancel(net_resolve_cb cb, void *arg)
{
    NET_GUARD;
    for (int k = 0; k < NRES; k++)
        if (res[k].used && res[k].cb == cb && res[k].arg == arg) {
            if (res[k].mdns) res[k].used = 0;
            else res[k].cb = 0;     // lwIP DNS still holds the pointer; finish quietly
        }
}

