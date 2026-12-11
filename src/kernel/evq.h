// evq.h - a program's event queue (ring of struct pin_event) with an
// overflow policy that never loses a key or button transition. Pure code
// (no kernel calls) so test/evq_host can drive it. GPL-2.0-or-later (this project).
#ifndef EVQ_H
#define EVQ_H

#include <stdint.h>
#include "pin_abi.h"

struct evq_stats {
    uint32_t merged;        // folded into a queued event (axis / mouse move / repeat)
    uint32_t pruned;        // superseded axis/move/repeat or duplicate status events removed
    uint32_t coalesced;     // opposite transitions of one key/button removed as a pair
    uint32_t dropped;       // droppable events (axis, repeat, move) dropped
    uint32_t lost;          // anything else that could not be queued (should stay 0)
};

// Append e to the ring q[cap] (head *h = oldest, tail *t = next free; one
// slot stays empty). When full: merge, prune, coalesce, then drop only
// droppable events (see evq.c). A queued event always lands at the old
// *t. track (may be NULL): an index into q that follows its event when
// the queue is compacted (-1 if that event is gone or was already read).
// Returns 0 queued as is, 1 queued after making room or merged (*t then
// unchanged), -1 not queued (stats->dropped for a droppable event, else
// stats->lost).
int evq_push(struct pin_event *q, int cap, int *h, int *t, const struct pin_event *e, struct evq_stats *st, int *track);

#endif
