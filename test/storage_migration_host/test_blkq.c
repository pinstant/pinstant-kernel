/* Model-check ordered queue, barriers, read overlays, removal and errors. GPL-2.0-or-later. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "blkq.h"
#include "cardguard.h"
struct backend { unsigned char disk[128][512], pending[8][512]; uint64_t lba; uint32_t n; int delay, failed; };
static int start(void *p, uint64_t lba, uint32_t n, const void *data)
{
    struct backend *b = p; assert(!b->n && n && n <= 8 && lba + n <= 128);
    b->lba = lba; b->n = n; b->delay = 2; memcpy(b->pending, data, (size_t)n * 512); return 0;
}
static int poll(void *p)
{
    struct backend *b = p; assert(b->n);
    if (b->failed) return -1;
    if (b->delay--) return 0;
    memcpy(b->disk[b->lba], b->pending, (size_t)b->n * 512); b->n = 0; return 1;
}
static void drain(struct blkq *q) { for (int k = 0; k < 10000 && q->count; k++) assert(blkq_poll(q, 1) >= 0); assert(!q->count); }
int main(void)
{
    struct cardguard guard = {0}; uint8_t cid[16] = {42}, wrong[16] = {43};
    assert(cardguard_accept(&guard, cid, 12345, 77)); cardguard_removed(&guard);
    assert(guard.missing && !cardguard_accept(&guard, wrong, 12345, 77));
    assert(!cardguard_accept(&guard, cid, 12346, 77));
    assert(!cardguard_accept(&guard, cid, 12345, 78));
    assert(cardguard_accept(&guard, cid, 12345, 77) && !guard.missing);
    struct backend b = {0}; struct blkq q;
    struct blkq_slot slots[32]; unsigned char data[32 * 512], sector[512], out[512];
    struct blkq_ops ops = {start, poll}; blkq_init(&q, slots, data, 32, 8, ops, &b);
    memset(sector, 1, sizeof sector); assert(!blkq_write(&q, 10, 1, sector));
    blkq_barrier(&q); memset(sector, 2, sizeof sector); assert(!blkq_write(&q, 10, 1, sector));
    assert(blkq_overlay(&q, 10, 1, out, 1) && out[0] == 2);
    assert(!blkq_poll(&q, 0) && !b.n); /* a read pending prevents starting writes */
    assert(blkq_poll(&q, 1) == 2 && q.flying == 1);
    while (q.flying) assert(blkq_poll(&q, 1) >= 0);
    assert(b.disk[10][0] == 1 && q.count == 1); /* old epoch reaches disk first */
    drain(&q); assert(b.disk[10][0] == 2);
    unsigned char reference[128][512] = {{0}}; memcpy(reference, b.disk, sizeof reference);
    srand(17);
    for (int k = 0; k < 6000; k++) {
        unsigned lba = (unsigned)rand() % 128;
        memset(sector, (unsigned char)rand(), sizeof sector);
        if (q.count == q.capacity) drain(&q);
        assert(!blkq_write(&q, lba, 1, sector)); memcpy(reference[lba], sector, 512);
        assert(blkq_overlay(&q, lba, 1, out, 1) && !memcmp(out, sector, 512));
        if (k % 7 == 0) blkq_barrier(&q);
        if (k % 3 == 0) assert(blkq_poll(&q, 1) >= 0);
    }
    drain(&q); assert(!memcmp(reference, b.disk, sizeof reference));
    assert(!blkq_write(&q, 1, 1, sector)); assert(blkq_poll(&q, 1) == 2); b.failed = 1;
    assert(blkq_poll(&q, 1) < 0 && q.error && q.count == 1); /* never silently retire failed writes */
    uint64_t generation = q.generation;
    assert(blkq_drop(&q) == 1 && q.generation == generation + 1 && !q.count);
    assert(!blkq_overlay(&q, 1, 1, out, 1));
    puts("block queue: epoch ordering, 6000 writes/overlays, read priority, removal and failure passed");
    return 0;
}
