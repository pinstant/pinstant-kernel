// conring.h - the serial console's transmit ring (kernel.c): log lines are
// queued here and written to the UART as its FIFO has room, so a log line
// no longer holds the caller for ~87 us a character (115200 baud). Pure C,
// host-tested in test/conring_host. GPL-2.0-or-later (this project). Agent G.
#ifndef CONRING_H
#define CONRING_H
#include <stdint.h>

#define CONRING_N 16384u                 // power of two

struct conring {
    char buf[CONRING_N];
    uint32_t head, tail;                 // free-running: head - tail = queued bytes
    uint32_t dropped;                    // bytes lost (only when the flush fallback gave up)
};

static inline uint32_t cr_count(const struct conring *r) { return r->head - r->tail; }
static inline uint32_t cr_room(const struct conring *r) { return CONRING_N - cr_count(r); }

// Queue one byte: 0, or -1 when full (the caller drains or flushes first).
static inline int cr_put(struct conring *r, char c)
{
    if (!cr_room(r)) return -1;
    r->buf[r->head++ & (CONRING_N - 1)] = c;
    return 0;
}

// Move queued bytes to the device while it has room: `room` says whether the
// TX FIFO takes a byte now, `tx` writes one. At most `max` bytes. Returns the
// bytes written. Never waits.
static inline uint32_t cr_drain(struct conring *r, int (*room)(void), void (*tx)(char), uint32_t max)
{
    uint32_t n = 0;
    while (n < max && cr_count(r) && room()) {
        tx(r->buf[r->tail++ & (CONRING_N - 1)]);
        n++;
    }
    return n;
}
#endif
