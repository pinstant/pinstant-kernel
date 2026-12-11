// nsock.h - the kernel's app-facing network surface: non-blocking, poll-style
// TCP client sockets, UDP sockets and name resolution, on top of lwIP.
// SPDX-License-Identifier: GPL-2.0-or-later
//
// This is the shape proposed for the `net` group of pin_abi.h (permission
// "net"): integer handles, no callbacks into the app, nothing ever blocks.
// The app (or libpinsys' HTTP client) calls these every frame; the kernel's
// main loop / pin_abi yield runs net_poll() which moves the packets.
//
//   int h = nsock_tcp_connect(ip, 80);
//   ... each frame:  st = nsock_state(h);           // CONNECTING -> OPEN
//                    n = nsock_send(h, p, len);      // bytes taken (0 = full)
//                    n = nsock_recv(h, buf, cap);    // >0 data, 0 none yet, NSOCK_E_EOF
//   nsock_close(h);
//
// Received data waits in the socket until the app reads it; the TCP window is
// only re-opened as it is read, so a slow reader throttles the sender rather
// than dropping data. Errors are negative and share PIN_E_* numbering.
#ifndef NET_NSOCK_H
#define NET_NSOCK_H

#include <stdint.h>
#include <stddef.h>

#define NSOCK_MAX            16

// states (nsock_state >= 0)
#define NSOCK_S_CONNECTING   1
#define NSOCK_S_OPEN         2     // connected, both directions
#define NSOCK_S_PEER_CLOSED  3     // peer sent FIN: buffered data still readable

// errors (PIN_E_* values; the last four are proposed additions)
#define NSOCK_E_INVAL        (-1)
#define NSOCK_E_NOMEM        (-3)
#define NSOCK_E_BADF         (-9)
#define NSOCK_E_TIMEDOUT     (-10)
#define NSOCK_E_AGAIN        (-17)
#define NSOCK_E_NOTCONN      (-18)   // network down / no IP yet
#define NSOCK_E_REFUSED      (-19)   // connection refused (RST on connect)
#define NSOCK_E_RESET        (-20)   // connection reset / aborted
#define NSOCK_E_EOF          (-21)   // peer closed and everything was read
#define NSOCK_E_NOTFOUND     (-22)   // name did not resolve

// TCP (client only: no listening sockets on the console)
int  nsock_tcp_connect(uint32_t ip_be, uint16_t port);   // handle >= 0
int  nsock_state(int h);                                 // NSOCK_S_* or error
long nsock_send(int h, const void *p, size_t n);         // bytes queued (0 = buffer full)
long nsock_send_space(int h);                            // bytes nsock_send would take now
long nsock_recv(int h, void *p, size_t n);               // >0 bytes, 0 none yet, <0 error/EOF
long nsock_recv_avail(int h);                            // bytes ready to read
int  nsock_close(int h);                                 // graceful (FIN); frees the handle
int  nsock_abort(int h);                                 // RST; frees the handle

// UDP (bind to local_port, 0 = ephemeral). Each socket has its own queue
// of received datagrams (copied out of lwIP's pbufs on arrival, so a deep
// queue never starves TCP of pool buffers); datagrams beyond it are dropped
// and counted. Datagrams longer than NSOCK_UDP_MAX are truncated.
//
// Draining: the kernel has no interrupts. The NIC ring (256 frames, the
// GENET maximum) is emptied by the per-frame net_poll and by every UDP
// receive call (net_rx_service). At line rate 256 frames last ~3 ms, so a
// program that receives bursts (video streaming) must poll its sockets in a
// loop while it waits, not once per frame: measured 400/400 of a 400 x
// 1400 B burst when polling, 255/400 when reading once per frame. A
// dedicated network-receive core is planned with SMP (later).
#define NSOCK_UDP_MAX            1472      // one Ethernet frame (MTU 1500 - IP - UDP)
#define NSOCK_UDP_QUEUE_DEFAULT  512       // datagrams (~750 KB)
#define NSOCK_UDP_QUEUE_MIN      8
#define NSOCK_UDP_QUEUE_MAX      8192      // ~12 MB
int  nsock_udp_open(uint16_t local_port);
long nsock_udp_sendto(int h, uint32_t ip_be, uint16_t port, const void *p, size_t n);
long nsock_udp_recvfrom(int h, void *p, size_t n, uint32_t *ip_be, uint16_t *port); // 0 = none
// Resize the queue (clamped to MIN..MAX); queued datagrams are kept (the
// oldest are dropped if they no longer fit). Returns the new depth.
long nsock_udp_set_queue(int h, uint32_t datagrams);

// Batch receive (recvmmsg-like): fill up to n messages, oldest first.
// Returns how many were filled (0 = none queued).
#define NSOCK_MSG_TRUNC 1                 // buffer (or NSOCK_UDP_MAX) was shorter than the datagram
struct nsock_udp_msg {
    void    *buf;                         // in
    uint32_t cap;                         // in: bytes at buf
    uint32_t len;                         // out: bytes stored
    uint32_t ip_be;                       // out: sender
    uint16_t port;                        // out: sender port
    uint16_t flags;                       // out: NSOCK_MSG_*
};
long nsock_udp_recv_batch(int h, struct nsock_udp_msg *m, uint32_t n);

struct nsock_udp_stats {
    uint64_t rx_datagrams;                // queued since open
    uint64_t rx_bytes;
    uint64_t rx_dropped;                  // queue full
    uint32_t queued, depth;
};
int  nsock_udp_stats(int h, struct nsock_udp_stats *st);

// Name resolution (".local" via mDNS, dotted quads, else DNS).
int  nsock_resolve_start(const char *name);              // handle >= 0
int  nsock_resolve_result(int h, uint32_t *ip_be);       // 0 pending, 1 done (handle freed), <0 failed (freed)
void nsock_resolve_cancel(int h);

// The kernel-side transport for src/lib/http.c (http_set_transport()).
struct http_transport;
const struct http_transport *nsock_http_transport(void);

#endif
