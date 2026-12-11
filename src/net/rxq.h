// rxq.h - byte queue of received lwIP pbufs (remote.c), for bodies far
// larger than 64 KB. pbuf_cat() is NOT used: a pbuf chain keeps its length
// in the u16 tot_len, which wraps once more than 64 KB is queued (with a
// 320 KB TCP window that happens as soon as the consumer - an SD/USB write -
// falls behind), and the reader then sees 0 or garbage and stalls with the
// window closed. Here the pbufs are linked through ->next only as a list of
// separate packets and the byte count is a uint32.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef RXQ_H
#define RXQ_H

#include <stdint.h>
#include <string.h>
#include "lwip/pbuf.h"

typedef struct {
    struct pbuf *head, *tail;   // single pbufs (lwIP chains are split on push)
    uint32_t off;               // bytes of head already consumed
    uint32_t n;                 // bytes queued (not yet consumed)
} rxq_t;

static inline void rxq_push(rxq_t *q, struct pbuf *p)
{
    while (p) {
        struct pbuf *next = p->next;        // the chain's reference to next becomes ours
        p->next = 0;
        p->tot_len = p->len;
        q->n += p->len;
        if (q->tail) q->tail->next = p; else q->head = p;
        q->tail = p;
        p = next;
    }
}

// Consume up to n bytes (copied to out unless it is NULL). Returns the count.
static inline uint32_t rxq_take(rxq_t *q, void *out, uint32_t n)
{
    uint32_t got = 0;
    while (q->head && got < n) {
        struct pbuf *p = q->head;
        uint32_t k = p->len - q->off;
        if (k > n - got) k = n - got;
        if (out) memcpy((uint8_t *)out + got, (const uint8_t *)p->payload + q->off, k);
        got += k;
        q->off += k;
        if (q->off == p->len) {
            q->head = p->next;
            if (!q->head) q->tail = 0;
            p->next = 0;
            pbuf_free(p);
            q->off = 0;
        }
    }
    q->n -= got;
    return got;
}

// Copy up to n bytes from the front without consuming them.
static inline uint32_t rxq_peek(const rxq_t *q, void *out, uint32_t n)
{
    uint32_t got = 0, off = q->off;
    for (const struct pbuf *p = q->head; p && got < n; p = p->next, off = 0) {
        uint32_t k = p->len - off;
        if (k > n - got) k = n - got;
        memcpy((uint8_t *)out + got, (const uint8_t *)p->payload + off, k);
        got += k;
    }
    return got;
}

static inline void rxq_clear(rxq_t *q)
{
    while (q->head) {
        struct pbuf *p = q->head;
        q->head = p->next;
        p->next = 0;
        pbuf_free(p);
    }
    q->tail = 0;
    q->off = q->n = 0;
}

#endif
