/* GPL-2.0-or-later */
#include <string.h>
#include "blkq.h"
void blkq_init(struct blkq *q, struct blkq_slot *slots, void *data, uint32_t capacity,
               uint32_t max_batch, struct blkq_ops ops, void *ctx)
{
    memset(q, 0, sizeof *q); q->slots = slots; q->data = data; q->capacity = capacity;
    q->max_batch = max_batch ? max_batch : 1; q->ops = ops; q->ctx = ctx;
}
int blkq_write(struct blkq *q, uint64_t lba, uint32_t n, const void *data)
{
    if (q->error || !q->capacity || !data || !n || lba > UINT64_MAX - n) return -1;
    if (n > q->capacity - q->count) return 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t s = (q->tail + q->count++) % q->capacity;
        q->slots[s].lba = lba + i; q->slots[s].epoch = q->epoch;
        memcpy(q->data + (size_t)s * 512, (const uint8_t *)data + (size_t)i * 512, 512);
    }
    return 0;
}
void blkq_barrier(struct blkq *q) { q->epoch++; }
static int find(const struct blkq *q, uint64_t lba)
{
    for (uint32_t i = q->count; i; i--) {
        uint32_t s = (q->tail + i - 1) % q->capacity;
        if (q->slots[s].lba == lba) return (int)s;
    }
    return -1;
}
int blkq_overlay(const struct blkq *q, uint64_t lba, uint32_t n, void *data, int all)
{
    if (!data || lba > UINT64_MAX - n) return 0;
    if (all) for (uint32_t i = 0; i < n; i++) if (find(q, lba + i) < 0) return 0;
    for (uint32_t i = 0; i < n; i++) {
        int s = find(q, lba + i);
        if (s >= 0) memcpy((uint8_t *)data + (size_t)i * 512, q->data + (size_t)s * 512, 512);
    }
    return all ? 1 : 0;
}
int blkq_poll(struct blkq *q, int allow_start)
{
    if (q->error) return -1;
    if (q->flying) {
        int r = q->ops.poll(q->ctx);
        if (r < 0) { q->error = 1; return -1; }
        if (!r) return 0;
        if (r == 2) return 2;
        q->tail = (q->tail + q->flying) % q->capacity;
        q->count -= q->flying; q->flying = 0;
        return q->count ? 2 : 1;
    }
    if (!q->count) return 1;
    if (!allow_start) return 0;
    uint32_t n = 1;
    while (n < q->count && n < q->max_batch && q->tail + n < q->capacity &&
           q->slots[q->tail + n].epoch == q->slots[q->tail].epoch &&
           q->slots[q->tail + n].lba == q->slots[q->tail].lba + n) n++;
    int r = q->ops.start(q->ctx, q->slots[q->tail].lba, n, q->data + (size_t)q->tail * 512);
    if (r < 0) { q->error = 1; return -1; }
    if (!r) { q->flying = n; return 2; }
    return 0;
}
uint32_t blkq_drop(struct blkq *q)
{
    uint32_t lost = q->count;
    q->tail = q->count = q->flying = q->epoch = 0;
    q->error = 0; q->generation++;
    return lost;
}
