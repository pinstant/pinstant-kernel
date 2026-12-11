// test_rxq.c - host test for src/net/rxq.h (remote tools upload path).
// Queues a 3 MB "upload" as 1460-byte pool pbufs (some arriving as lwIP
// chains), with up to 320 KB (the TCP window) waiting at a time, drains it in
// odd-sized reads and checks every byte. Also shows the bug it replaces:
// pbuf_cat() past 64 KB wraps the u16 tot_len.
//   cc -DNET_HOST -Itest/net -Isrc/net -Isrc/net/lwip/src/include test/net/test_rxq.c \
//      src/net/lwip/src/core/{pbuf,mem,memp,def,stats,init}.c -o test_rxq   (see run_rxq.sh)
// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <stdlib.h>
#include "lwip/mem.h"
#include "lwip/memp.h"
#include "lwip/pbuf.h"
#include "rxq.h"

u32_t sys_now(void) { return 0; }
// pbuf.c frees out-of-order TCP data under pool pressure; not needed here.
void tcp_free_ooseq(struct tcp_pcb *pcb) { (void)pcb; }
struct tcp_pcb *tcp_active_pcbs;
void net_platform_assert(const char *msg, const char *file, int line)
{
    printf("lwIP assert: %s (%s:%d)\nFAIL\n", msg, file, line);
    exit(1);
}

static struct pbuf *mk(uint32_t *pos, uint16_t len)
{
    struct pbuf *p = pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
    if (!p) return 0;
    for (struct pbuf *q = p; q; q = q->next)
        for (uint16_t i = 0; i < q->len; i++) ((uint8_t *)q->payload)[i] = (uint8_t)((*pos)++ * 7 + 3);
    return p;
}

int main(void)
{
    mem_init();
    memp_init();
    int fails = 0;

    // 1. the old way: pbuf_cat past 64 KB
    {
        uint32_t pos = 0, real = 0;
        struct pbuf *h = 0;
        for (int i = 0; i < 60; i++) {
            struct pbuf *p = mk(&pos, 1460);
            real += 1460;
            if (h) pbuf_cat(h, p); else h = p;
        }
        printf("pbuf_cat: %u bytes queued, tot_len says %u%s\n", real, h->tot_len,
               h->tot_len != real ? "  <- wrapped (old remote.c stalled here)" : "");
        pbuf_free(h);
    }

    // 2. rxq with a 3 MB body
    const uint32_t total = 3u << 20, window = 320 * 1024;
    uint32_t in = 0, outpos = 0, max_q = 0;
    rxq_t q = { 0 };
    static uint8_t buf[16384];
    uint32_t sizes[] = { 1, 13, 4096, 16384, 777, 16384, 2 };
    int si = 0;
    while (outpos < total) {
        while (in < total && q.n + 2920 <= window) {     // the peer fills the window
            uint16_t len = (uint16_t)(total - in < 1460 ? total - in : 1460);
            struct pbuf *p;
            if ((in / 1460) % 5 == 0 && total - in >= 2920) {   // sometimes a 2-pbuf chain
                p = mk(&in, 1460);
                struct pbuf *p2 = mk(&in, 1460);
                if (!p || !p2) { printf("pool exhausted\n"); return 1; }
                pbuf_cat(p, p2);
            } else {
                p = mk(&in, len);
                if (!p) { printf("pool exhausted at %u queued\n", q.n); return 1; }
            }
            rxq_push(&q, p);
            if (q.n > max_q) max_q = q.n;
        }
        if (q.n >= 14) {                                 // ws_input-style peek
            uint8_t a[14], b[14];
            rxq_peek(&q, a, 14);
            for (int i = 0; i < 14; i++) b[i] = (uint8_t)((outpos + i) * 7 + 3);
            if (memcmp(a, b, 14)) { printf("peek mismatch at %u\n", outpos); fails++; break; }
        }
        uint32_t want = sizes[si++ % 7];
        uint32_t got = rxq_take(&q, buf, want);
        for (uint32_t i = 0; i < got; i++)
            if (buf[i] != (uint8_t)((outpos + i) * 7 + 3)) { printf("data mismatch at %u\n", outpos + i); fails++; goto done; }
        outpos += got;
        if (q.n != in - outpos) { printf("count wrong: %u vs %u\n", q.n, in - outpos); fails++; break; }
    }
done:
    printf("rxq: %u of %u bytes through, up to %u queued, %u left\n", outpos, total, max_q, q.n);
    if (outpos != total || q.n) fails++;
    rxq_clear(&q);
    // every pool pbuf must be back
    struct pbuf *probe[1024];
    int k = 0;
    while (k < 1024 && (probe[k] = pbuf_alloc(PBUF_RAW, 1460, PBUF_POOL))) k++;
    printf("pool after: %d pbufs free\n", k);
    for (int i = 0; i < k; i++) pbuf_free(probe[i]);
    if (k < PBUF_POOL_SIZE) { printf("leak: %d of %d\n", k, PBUF_POOL_SIZE); fails++; }
    printf(fails ? "FAIL\n" : "PASS\n");
    return fails != 0;
}
