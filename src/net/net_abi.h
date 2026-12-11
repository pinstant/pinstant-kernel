// net_abi.h - kernel side of the pin_abi `net` group (see net_abi.c).
// `owner` is the calling program (struct prog *); handles are per owner.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef NET_ABI_H
#define NET_ABI_H

#include <stdint.h>

struct pin_net_info;

int      netabi_info(struct pin_net_info *o);
uint32_t netabi_flags(void);                 // PIN_NET_LINK | PIN_NET_CONFIGURED
int      netabi_resolve_start(const void *owner, const char *name);
int      netabi_resolve_result(const void *owner, int h, uint32_t *ip_be);
void     netabi_resolve_cancel(const void *owner, int h);
int      netabi_tcp_connect(const void *owner, uint32_t ip_be, uint16_t port);
int      netabi_state(const void *owner, int h);
int64_t  netabi_send(const void *owner, int h, const void *p, uint64_t n);
int64_t  netabi_send_space(const void *owner, int h);
int64_t  netabi_recv(const void *owner, int h, void *p, uint64_t n);
int64_t  netabi_recv_avail(const void *owner, int h);
int      netabi_close(const void *owner, int h);
int      netabi_abort(const void *owner, int h);
int      netabi_udp_open(const void *owner, uint16_t local_port);
int64_t  netabi_udp_sendto(const void *owner, int h, uint32_t ip_be, uint16_t port, const void *p, uint64_t n);
int64_t  netabi_udp_recvfrom(const void *owner, int h, void *p, uint64_t n, uint32_t *ip_be, uint16_t *port);
struct nsock_udp_msg;
struct netabi_udp_stats {                 // = proposed struct pin_udp_stats (40 bytes)
    uint64_t rx_datagrams, rx_bytes;      // queued on this socket since open
    uint64_t rx_dropped;                  // this socket's queue was full
    uint32_t queued, depth;               // now / capacity (datagrams)
    uint32_t nic_rx_discards, _pad;       // whole NIC: frames dropped because the RX ring was full
};
int64_t  netabi_udp_set_queue(const void *owner, int h, uint32_t datagrams);   // -> new depth
int64_t  netabi_udp_recv_batch(const void *owner, int h, struct nsock_udp_msg *m, uint32_t n);
int      netabi_udp_stats(const void *owner, int h, struct netabi_udp_stats *st);
int      netabi_release(const void *owner);  // abort/cancel everything owner opened; returns count
// Move packets (sys_yield / present pause points). Returns the new flags
// when link/address changed since the last call, else -1.
int      netabi_pump(void);
// Core 0's bounded packet/timer/remote step; HTTP client callbacks stay on
// the foreground in stage 2 step 4 (net_kernel_frame/idle).
void     net_kernel_chore(void);

#endif
