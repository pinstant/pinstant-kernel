// udpsink.c - UDP burst-loss measurement (remote tools: /v1/debug/udpsink).
// A socket that counts what arrives. The sender (tools: pinctl udpburst)
// puts a burst id and a sequence number in the first 8 bytes of each
// datagram, so loss is counted exactly. Two drain modes:
//   frame - drained once per frame from remote_poll, like a program that
//           reads its socket once per frame (the NIC ring is drained by the
//           per-frame net_poll only);
//   spin  - the request blocks for ms milliseconds draining the NIC and the
//           socket continuously, like a program that polls in a tight loop
//           (net_rx_service on every receive call).
// SPDX-License-Identifier: GPL-2.0-or-later


#include "udpsink.h"
#include "nsock.h"
#include "net.h"
#include "../kernel/genet.h"
#include <stdio.h>
#include <string.h>

static int sh = -1, spin;
static uint32_t burst_id, nseen, maxseq, first_ms, last_ms;
static uint64_t got, bytes;
static uint32_t disc0, frames0;
static uint8_t seen[8192 / 8];
static uint32_t drains, max_batch;

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void take(void)
{
    static uint8_t buf[16][NSOCK_UDP_MAX];
    struct nsock_udp_msg m[16];
    for (;;) {
        for (int i = 0; i < 16; i++) { m[i].buf = buf[i]; m[i].cap = NSOCK_UDP_MAX; }
        long n = nsock_udp_recv_batch(sh, m, 16);
        if (n <= 0) return;
        drains++;
        if ((uint32_t)n > max_batch) max_batch = (uint32_t)n;
        for (long i = 0; i < n; i++) {
            got++; bytes += m[i].len;
            last_ms = net_now_ms();
            if (got == 1) first_ms = last_ms;
            if (m[i].len < 8) continue;
            uint32_t id = rd32(buf[i]), seq = rd32(buf[i] + 4);
            if (id != burst_id) { burst_id = id; memset(seen, 0, sizeof seen); nseen = 0; maxseq = 0; }
            if (seq >= 8192) continue;
            if (!(seen[seq >> 3] & (1u << (seq & 7)))) { seen[seq >> 3] |= (uint8_t)(1u << (seq & 7)); nseen++; }
            if (seq + 1 > maxseq) maxseq = seq + 1;
        }
        if (n < 16) return;
    }
}

void udpsink_stop(void)
{
    if (sh >= 0) nsock_close(sh);
    sh = -1;
}

int udpsink_start(uint16_t port, uint32_t depth, int spin_ms)
{
    udpsink_stop();
    sh = nsock_udp_open(port);
    if (sh < 0) return sh;
    if (depth) nsock_udp_set_queue(sh, depth);
    got = bytes = 0; nseen = maxseq = burst_id = 0; drains = max_batch = 0;
    first_ms = last_ms = 0;
    memset(seen, 0, sizeof seen);
    struct genet_stats g;
    genet_get_stats(&g);
    disc0 = g.rx_discards; frames0 = g.rx_frames;
    spin = spin_ms > 0;
    if (spin) {
        if (spin_ms > 5000) spin_ms = 5000;
        uint32_t end = net_now_ms() + (uint32_t)spin_ms;
        while ((int32_t)(net_now_ms() - end) < 0) {
            net_rx_service();
            take();
        }
    }
    return 0;
}

void udpsink_poll(void)
{
    if (sh >= 0 && !spin) take();               // frame mode: no extra NIC drain
}

int udpsink_report(char *o, size_t cap)
{
    if (sh < 0) return snprintf(o, cap, "{\"ok\":false,\"error\":\"no sink\"}\n");
    struct nsock_udp_stats u;
    nsock_udp_stats(sh, &u);
    struct genet_stats g;
    genet_get_stats(&g);
    return snprintf(o, cap,
        "{\"ok\":true,\"mode\":\"%s\",\"depth\":%u,\"received\":%llu,\"bytes\":%llu,"
        "\"burst\":%u,\"unique\":%u,\"expected\":%u,\"lost\":%u,"
        "\"socket_dropped\":%llu,\"nic_discards\":%u,\"nic_frames\":%u,"
        "\"drains\":%u,\"max_batch\":%u,\"span_ms\":%u}\n",
        spin ? "spin" : "frame", u.depth, (unsigned long long)got, (unsigned long long)bytes,
        burst_id, nseen, maxseq, maxseq - nseen,
        (unsigned long long)u.rx_dropped, g.rx_discards - disc0, g.rx_frames - frames0,
        drains, max_batch, last_ms - first_ms);
}

