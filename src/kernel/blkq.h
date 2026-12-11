/* Backend-neutral ordered sector write queue. GPL-2.0-or-later. */
#ifndef BLKQ_H
#define BLKQ_H
#include <stdint.h>
#include <stddef.h>
struct blkq_slot { uint64_t lba; uint32_t epoch; };
struct blkq_ops {
    int (*start)(void *ctx, uint64_t lba, uint32_t n, const void *data); /* 0 accepted, 1 busy, -1 failed */
    int (*poll)(void *ctx); /* 0 waiting, 1 durable completion, 2 progress, -1 failed */
};
struct blkq {
    struct blkq_slot *slots;
    uint8_t *data;
    uint32_t capacity, tail, count, epoch, flying, max_batch;
    uint64_t generation;
    int error;
    struct blkq_ops ops;
    void *ctx;
};
void blkq_init(struct blkq *q, struct blkq_slot *slots, void *data, uint32_t capacity,
               uint32_t max_batch, struct blkq_ops ops, void *ctx);
/* Atomic enqueue: no change if there is not room for every requested sector. */
int blkq_write(struct blkq *q, uint64_t lba, uint32_t n, const void *data);
void blkq_barrier(struct blkq *q); /* separate epochs: never reorder/merge across f_sync */
int blkq_overlay(const struct blkq *q, uint64_t lba, uint32_t n, void *data, int require_all);
/* One bounded backend operation. 0 waiting, 1 drained, 2 progress, -1 failed.
 * allow_start=0 prioritizes a pending read. */
int blkq_poll(struct blkq *q, int allow_start);
/* Device removal: invalidate queued/cache data. Never claim queued bytes durable. */
uint32_t blkq_drop(struct blkq *q);
#endif
