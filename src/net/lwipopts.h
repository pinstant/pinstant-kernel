// lwipopts.h - lwIP configuration for the Pi 400 console (NO_SYS=1, polled).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Everything is driven from net_poll() on the main loop: no threads, no
// interrupts, no sockets. Memory comes from lwIP's own static pools (BSS).
#ifndef LWIPOPTS_H
#define LWIPOPTS_H

#define NO_SYS                      1
#define SYS_LIGHTWEIGHT_PROT        0
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define LWIP_TIMERS                 1
#define LWIP_SINGLE_NETIF           0      // GENET + Wi-Fi (net_netif_register)

// --- memory ---
#define MEM_ALIGNMENT               8
#define MEM_SIZE                    (512 * 1024)
#define MEM_LIBC_MALLOC             0
#define MEMP_MEM_MALLOC             0
#define MEMP_NUM_PBUF               128
#define MEMP_NUM_RAW_PCB            2
#define MEMP_NUM_UDP_PCB            8
#define MEMP_NUM_TCP_PCB            16
#define MEMP_NUM_TCP_PCB_LISTEN     2
#define MEMP_NUM_TCP_SEG            1024
#define MEMP_NUM_REASSDATA          4
#define MEMP_NUM_ARP_QUEUE          16
#define MEMP_NUM_SYS_TIMEOUT        (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 8)
#define PBUF_POOL_SIZE              768
// PBUF_POOL_BUFSIZE default: MSS + headers + ETH_PAD -> one frame per pbuf

// --- link layer ---
#define LWIP_ARP                    1
#define ARP_TABLE_SIZE              16
#define ARP_QUEUEING                1
#define ETH_PAD_SIZE                2      // GENET RBUF_ALIGN_2B: IP header 4-aligned
#define LWIP_ETHERNET               1

// --- IPv4 ---
#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define IP_FORWARD                  0
#define IP_REASSEMBLY               1
#define IP_FRAG                     0
#define LWIP_ICMP                   1      // answer pings (diagnostics)
#define LWIP_RAW                    0
#define LWIP_IGMP                   1      // mDNS group membership
#define LWIP_MULTICAST_TX_OPTIONS   1

// --- DHCP / DNS ---
#define LWIP_DHCP                   1
#define LWIP_ACD                    0
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_AUTOIP                 0
#define LWIP_DNS                    1
#define DNS_TABLE_SIZE              8
#define DNS_MAX_NAME_LENGTH         128
#define DNS_MAX_SERVERS             2
#define LWIP_DHCP_MAX_DNS_SERVERS   2
#define DNS_LOCAL_HOSTLIST          0

// --- UDP / TCP ---
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define TCP_MSS                     1460
#define LWIP_WND_SCALE              1
#define TCP_RCV_SCALE               3
// The receive window is bounded by what the 256-entry GENET RX ring can
// hold between two polls (256 x 1460 = 373 KB).
#define TCP_WND                     (320 * 1024)
#define TCP_SND_BUF                 (64 * 1024)
#define TCP_SND_QUEUELEN            ((4 * TCP_SND_BUF + TCP_MSS - 1) / TCP_MSS)
#define TCP_QUEUE_OOSEQ             1
#define LWIP_TCP_SACK_OUT           1
#define LWIP_TCP_MAX_SACK_NUM       4
#define TCP_LISTEN_BACKLOG          0
#define LWIP_TCP_KEEPALIVE          1
#define TCP_OVERSIZE                TCP_MSS
#define LWIP_TCP_TIMESTAMPS         0
#define LWIP_ALTCP                  0      // TLS lives above the socket layer (SDK)
#define LWIP_ALTCP_TLS              0

// --- netif ---
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_TX_SINGLE_PBUF   0

// --- checksums: software (A72 is fast enough at gigabit rates) ---
#define LWIP_CHKSUM_ALGORITHM       3

// --- off ---
#define LWIP_STATS                  0
#define LWIP_STATS_DISPLAY          0
#define PPP_SUPPORT                 0
#define LWIP_HAVE_LOOPIF            0
#define LWIP_NETIF_LOOPBACK         0
#define LWIP_DEBUG                  0

#endif
