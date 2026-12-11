// nsock.c - non-blocking, poll-style sockets over lwIP's raw API (nsock.h).
// SPDX-License-Identifier: GPL-2.0-or-later


#include "nsock.h"
#include "net.h"
#include "../lib/http.h"

#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/pbuf.h"
#include "lwip/netif.h"

#include <string.h>
#include "net_guard.h"
#include <stdlib.h>

#define RQ_N  1024        // queued pbuf chains per socket (lwIP retries when full)

enum { T_FREE, T_TCP, T_UDP };

// One received datagram, copied out of its pbuf on arrival.
struct uslot { uint32_t ip; uint16_t port, len; uint16_t orig_len, _pad; uint8_t data[NSOCK_UDP_MAX]; };

struct ns {
    int type;
    int state;                    // NSOCK_S_* or error
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    struct pbuf *rq[RQ_N];        // TCP receive queue (chains, tot_len <= 64K each)
    uint32_t rq_head, rq_tail;    // ring indices
    uint32_t rq_off;              // bytes consumed of rq[head]
    uint32_t rq_bytes;            // unread bytes
    struct uslot *uq;             // UDP receive ring (malloc'd, uq_cap slots)
    uint32_t uq_cap, uq_head, uq_tail;
    uint64_t u_rx, u_bytes, u_drop;
};
static struct ns socks[NSOCK_MAX];

static struct ns *get(int h, int type)
{
    if (h < 0 || h >= NSOCK_MAX || socks[h].type != type) return 0;
    return &socks[h];
}

static int alloc_sock(int type)
{
    for (int i = 0; i < NSOCK_MAX; i++)
        if (socks[i].type == T_FREE) {
            memset(&socks[i], 0, sizeof socks[i]);
            socks[i].type = type;
            return i;
        }
    return NSOCK_E_NOMEM;
}

static void free_queues(struct ns *s)
{
    while (s->rq_head != s->rq_tail) { pbuf_free(s->rq[s->rq_head % RQ_N]); s->rq_head++; }
    free(s->uq);
    s->uq = 0;
    s->uq_cap = s->uq_head = s->uq_tail = 0;
    s->rq_bytes = 0;
}

static int net_up(void)
{
    return netif_default && netif_is_up(netif_default) && netif_is_link_up(netif_default) &&
           !ip4_addr_isany_val(*netif_ip4_addr(netif_default));
}

// ------------------------------------------------------------------- TCP --
static err_t t_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)pcb; (void)err;
    struct ns *s = (struct ns *)arg;
    if (!s) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p) { if (s->state == NSOCK_S_OPEN) s->state = NSOCK_S_PEER_CLOSED; return ERR_OK; }
    if (s->rq_tail - s->rq_head >= RQ_N) return ERR_MEM;    // lwIP keeps it and retries
    s->rq[s->rq_tail % RQ_N] = p;
    s->rq_tail++;
    s->rq_bytes += p->tot_len;
    return ERR_OK;
}

static err_t t_connected(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)pcb;
    struct ns *s = (struct ns *)arg;
    if (s) s->state = err == ERR_OK ? NSOCK_S_OPEN : NSOCK_E_REFUSED;
    return ERR_OK;
}

static void t_err(void *arg, err_t err)
{
    struct ns *s = (struct ns *)arg;
    if (!s) return;
    s->tcp = 0;                                     // freed by lwIP
    if (s->state == NSOCK_S_CONNECTING) s->state = err == ERR_TIMEOUT ? NSOCK_E_TIMEDOUT : NSOCK_E_REFUSED;
    else if (s->state > 0) s->state = NSOCK_E_RESET;
}

int nsock_tcp_connect(uint32_t ip_be, uint16_t port)
{
    NET_GUARD;
    if (!net_up()) return NSOCK_E_NOTCONN;
    int h = alloc_sock(T_TCP);
    if (h < 0) return h;
    struct ns *s = &socks[h];
    s->tcp = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!s->tcp) { s->type = T_FREE; return NSOCK_E_NOMEM; }
    tcp_arg(s->tcp, s);
    tcp_recv(s->tcp, t_recv);
    tcp_err(s->tcp, t_err);
    tcp_nagle_disable(s->tcp);
    s->state = NSOCK_S_CONNECTING;
    ip_addr_t a;
    ip_addr_set_ip4_u32_val(a, ip_be);
    if (tcp_connect(s->tcp, &a, port, t_connected) != ERR_OK) {
        tcp_arg(s->tcp, 0); tcp_abort(s->tcp);
        s->type = T_FREE;
        return NSOCK_E_NOMEM;
    }
    return h;
}

int nsock_state(int h)
{
    NET_GUARD;
    struct ns *s = get(h, T_TCP);
    if (!s) return NSOCK_E_BADF;
    if (s->state == NSOCK_S_PEER_CLOSED && !s->rq_bytes) return NSOCK_E_EOF;
    return s->state;
}

long nsock_send_space(int h)
{
    NET_GUARD;
    struct ns *s = get(h, T_TCP);
    if (!s) return NSOCK_E_BADF;
    if (s->state < 0) return s->state;
    if (!s->tcp || s->state != NSOCK_S_OPEN) return s->state == NSOCK_S_CONNECTING ? 0 : NSOCK_E_RESET;
    long room = (long)tcp_sndbuf(s->tcp);
    if (tcp_sndqueuelen(s->tcp) >= TCP_SND_QUEUELEN - 4) room = 0;
    return room;
}

long nsock_send(int h, const void *p, size_t n)
{
    NET_GUARD;
    long room = nsock_send_space(h);
    if (room <= 0) return room;
    struct ns *s = &socks[h];
    size_t done = 0;
    while (done < n && room > 0) {
        size_t k = n - done;
        if (k > (size_t)room) k = (size_t)room;
        if (k > 0xFFFF) k = 0xFFFF;
        err_t e = tcp_write(s->tcp, (const uint8_t *)p + done, (u16_t)k,
                            TCP_WRITE_FLAG_COPY | (done + k < n ? TCP_WRITE_FLAG_MORE : 0));
        if (e == ERR_MEM) break;
        if (e != ERR_OK) return done ? (long)done : NSOCK_E_RESET;
        done += k;
        room -= (long)k;
    }
    tcp_output(s->tcp);
    return (long)done;
}

long nsock_recv_avail(int h)
{
    NET_GUARD;
    struct ns *s = get(h, T_TCP);
    if (!s) return NSOCK_E_BADF;
    return (long)s->rq_bytes;
}

long nsock_recv(int h, void *p, size_t n)
{
    NET_GUARD;
    struct ns *s = get(h, T_TCP);
    if (!s) return NSOCK_E_BADF;
    size_t done = 0;
    while (done < n && s->rq_head != s->rq_tail) {
        struct pbuf *q = s->rq[s->rq_head % RQ_N];
        size_t k = q->tot_len - s->rq_off;
        if (k > n - done) k = n - done;
        pbuf_copy_partial(q, (uint8_t *)p + done, (u16_t)k, (u16_t)s->rq_off);
        s->rq_off += (uint32_t)k;
        done += k;
        if (s->rq_off == q->tot_len) { pbuf_free(q); s->rq_head++; s->rq_off = 0; }
    }
    s->rq_bytes -= (uint32_t)done;
    if (done && s->tcp) {
        for (size_t left = done; left; ) {         // re-open the window
            u16_t k = left > 0xFFFF ? 0xFFFF : (u16_t)left;
            tcp_recved(s->tcp, k);
            left -= k;
        }
    }
    if (done) return (long)done;
    if (s->state == NSOCK_S_PEER_CLOSED) return NSOCK_E_EOF;
    if (s->state < 0) return s->state;
    return 0;
}

static int close_common(int h, int abort)
{
    struct ns *s = get(h, T_TCP);
    if (!s) {
        s = get(h, T_UDP);
        if (!s) return NSOCK_E_BADF;
        if (s->udp) udp_remove(s->udp);
        free_queues(s);
        s->type = T_FREE;
        return 0;
    }
    if (s->tcp) {
        tcp_arg(s->tcp, 0); tcp_recv(s->tcp, 0); tcp_err(s->tcp, 0);
        if (abort || tcp_close(s->tcp) != ERR_OK) tcp_abort(s->tcp);
        s->tcp = 0;
    }
    free_queues(s);
    s->type = T_FREE;
    return 0;
}
int nsock_close(int h) {
    NET_GUARD; return close_common(h, 0); }
int nsock_abort(int h) {
    NET_GUARD; return close_common(h, 1); }

// ------------------------------------------------------------------- UDP --
static void u_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *addr, u16_t port)
{
    (void)pcb;
    struct ns *s = (struct ns *)arg;
    if (!s || !s->uq) { pbuf_free(p); return; }
    if (s->uq_tail - s->uq_head >= s->uq_cap) { s->u_drop++; pbuf_free(p); return; }
    struct uslot *e = &s->uq[s->uq_tail % s->uq_cap];
    uint16_t k = p->tot_len < NSOCK_UDP_MAX ? p->tot_len : NSOCK_UDP_MAX;
    pbuf_copy_partial(p, e->data, k, 0);      // copy now: the pbuf goes straight back to the pool
    e->len = k; e->orig_len = p->tot_len;
    e->ip = ip4_addr_get_u32(ip_2_ip4(addr)); e->port = port;
    s->uq_tail++;
    s->u_rx++; s->u_bytes += p->tot_len;
    pbuf_free(p);
}

static int u_alloc(struct ns *s, uint32_t want)
{
    if (want < NSOCK_UDP_QUEUE_MIN) want = NSOCK_UDP_QUEUE_MIN;
    if (want > NSOCK_UDP_QUEUE_MAX) want = NSOCK_UDP_QUEUE_MAX;
    while (want & (want - 1)) want &= want - 1;   // power of two: the ring indices may wrap
    struct uslot *q = 0;
    while (want >= NSOCK_UDP_QUEUE_MIN && !(q = malloc(sizeof *q * want))) want /= 2;
    if (!q) return -1;
    uint32_t n = s->uq_tail - s->uq_head, k = 0;
    if (n > want) { s->u_drop += n - want; s->uq_head += n - want; n = want; }   // keep the newest
    for (; k < n; k++) q[k] = s->uq[(s->uq_head + k) % s->uq_cap];
    free(s->uq);
    s->uq = q; s->uq_cap = want; s->uq_head = 0; s->uq_tail = n;
    return 0;
}

int nsock_udp_open(uint16_t local_port)
{
    NET_GUARD;
    int h = alloc_sock(T_UDP);
    if (h < 0) return h;
    struct ns *s = &socks[h];
    s->udp = udp_new_ip_type(IPADDR_TYPE_V4);
    if (!s->udp || u_alloc(s, NSOCK_UDP_QUEUE_DEFAULT) || udp_bind(s->udp, IP4_ADDR_ANY, local_port) != ERR_OK) {
        if (s->udp) udp_remove(s->udp);
        free_queues(s);
        s->type = T_FREE;
        return NSOCK_E_NOMEM;
    }
    udp_recv(s->udp, u_recv, s);
    s->state = NSOCK_S_OPEN;
    return h;
}

long nsock_udp_set_queue(int h, uint32_t datagrams)
{
    NET_GUARD;
    struct ns *s = get(h, T_UDP);
    if (!s) return NSOCK_E_BADF;
    if (u_alloc(s, datagrams)) return NSOCK_E_NOMEM;
    return (long)s->uq_cap;
}

long nsock_udp_sendto(int h, uint32_t ip_be, uint16_t port, const void *p, size_t n)
{
    NET_GUARD;
    struct ns *s = get(h, T_UDP);
    if (!s) return NSOCK_E_BADF;
    if (n > NSOCK_UDP_MAX) return NSOCK_E_INVAL;
    if (!net_up()) return NSOCK_E_NOTCONN;
    struct pbuf *b = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
    if (!b) return NSOCK_E_NOMEM;
    pbuf_take(b, p, (u16_t)n);
    ip_addr_t a;
    ip_addr_set_ip4_u32_val(a, ip_be);
    err_t e = udp_sendto(s->udp, b, &a, port);
    pbuf_free(b);
    return e == ERR_OK ? (long)n : NSOCK_E_AGAIN;
}

long nsock_udp_recvfrom(int h, void *p, size_t n, uint32_t *ip_be, uint16_t *port)
{
    NET_GUARD;
    struct ns *s = get(h, T_UDP);
    if (!s) return NSOCK_E_BADF;
    if (s->uq_head == s->uq_tail) return 0;
    struct uslot *e = &s->uq[s->uq_head % s->uq_cap];
    size_t k = e->len < n ? e->len : n;       // excess is truncated
    memcpy(p, e->data, k);
    if (ip_be) *ip_be = e->ip;
    if (port) *port = e->port;
    s->uq_head++;
    return (long)k;
}

long nsock_udp_recv_batch(int h, struct nsock_udp_msg *m, uint32_t n)
{
    NET_GUARD;
    struct ns *s = get(h, T_UDP);
    if (!s) return NSOCK_E_BADF;
    if (n && !m) return NSOCK_E_INVAL;
    uint32_t i = 0;
    for (; i < n && s->uq_head != s->uq_tail; i++, s->uq_head++) {
        struct uslot *e = &s->uq[s->uq_head % s->uq_cap];
        uint32_t k = e->len < m[i].cap ? e->len : m[i].cap;
        if (k) memcpy(m[i].buf, e->data, k);
        m[i].len = k; m[i].ip_be = e->ip; m[i].port = e->port;
        m[i].flags = k < e->orig_len ? NSOCK_MSG_TRUNC : 0;
    }
    return (long)i;
}

int nsock_udp_stats(int h, struct nsock_udp_stats *st)
{
    NET_GUARD;
    struct ns *s = get(h, T_UDP);
    if (!s) return NSOCK_E_BADF;
    if (!st) return NSOCK_E_INVAL;
    st->rx_datagrams = s->u_rx; st->rx_bytes = s->u_bytes; st->rx_dropped = s->u_drop;
    st->queued = s->uq_tail - s->uq_head; st->depth = s->uq_cap;
    return 0;
}

// ------------------------------------------------------------ resolution --
#define NRH 8
struct rh { int used, done, ok; uint32_t ip; };
static struct rh rhs[NRH];

static void r_cb(const char *name, int ok, uint32_t ip, void *arg)
{
    (void)name;
    struct rh *r = (struct rh *)arg;
    r->done = 1; r->ok = ok; r->ip = ip;
}

int nsock_resolve_start(const char *name)
{
    NET_GUARD;
    for (int i = 0; i < NRH; i++)
        if (!rhs[i].used) {
            memset(&rhs[i], 0, sizeof rhs[i]);
            rhs[i].used = 1;
            int e = net_resolve_async(name, r_cb, &rhs[i]);
            if (e < 0) { rhs[i].used = 0; return e == -1 ? NSOCK_E_INVAL : NSOCK_E_NOMEM; }
            return i;
        }
    return NSOCK_E_NOMEM;
}

int nsock_resolve_result(int h, uint32_t *ip_be)
{
    NET_GUARD;
    if (h < 0 || h >= NRH || !rhs[h].used) return NSOCK_E_BADF;
    struct rh *r = &rhs[h];
    if (!r->done) return 0;
    r->used = 0;
    if (!r->ok) return NSOCK_E_NOTFOUND;
    if (ip_be) *ip_be = r->ip;
    return 1;
}

void nsock_resolve_cancel(int h)
{
    NET_GUARD;
    if (h < 0 || h >= NRH || !rhs[h].used) return;
    net_resolve_cancel(r_cb, &rhs[h]);
    rhs[h].used = 0;
}

// ------------------------------------------- transport for src/lib/http.c --
static int tr_resolve_start(void *c, const char *host) { (void)c; return nsock_resolve_start(host); }
static int tr_resolve_result(void *c, int h, uint32_t *ip) { (void)c; return nsock_resolve_result(h, ip); }
static void tr_resolve_cancel(void *c, int h) { (void)c; nsock_resolve_cancel(h); }
static int tr_connect(void *c, uint32_t ip, uint16_t port, int tls, const char *host)
{
    (void)c; (void)host;
    if (tls) return NSOCK_E_INVAL;          // no TLS transport yet
    return nsock_tcp_connect(ip, port);
}
static int tr_state(void *c, int h) { (void)c; return nsock_state(h); }
static long tr_send(void *c, int h, const void *p, size_t n) { (void)c; return nsock_send(h, p, n); }
static long tr_recv(void *c, int h, void *p, size_t n) { (void)c; return nsock_recv(h, p, n); }
static void tr_close(void *c, int h, int abort) { (void)c; if (abort) nsock_abort(h); else nsock_close(h); }
static uint32_t tr_now(void *c) { (void)c; return net_now_ms(); }

static const struct http_transport transport = {
    0, tr_resolve_start, tr_resolve_result, tr_resolve_cancel, tr_connect,
    tr_state, tr_send, tr_recv, tr_close, tr_now,
};
const struct http_transport *nsock_http_transport(void) { return &transport; }

