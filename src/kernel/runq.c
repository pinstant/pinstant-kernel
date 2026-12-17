// runq.c - whose turn it is on a shared core (runq.h). GPL-2.0-or-later. Agent D.
#include <string.h>
#include "runq.h"

void runq_init(struct runq *q)
{
    memset(q, 0, sizeof *q);
    q->running = -1;
    q->last[0] = q->last[1] = RUNQ_MAX - 1;
}

static int ok(int i) { return i >= 0 && i < RUNQ_MAX; }

void runq_add(struct runq *q, int i, int high)
{
    if (!ok(i)) return;
    memset(&q->e[i], 0, sizeof q->e[i]);
    q->e[i].used = 1;
    q->e[i].high = high ? 1 : 0;
}

void runq_remove(struct runq *q, int i)
{
    if (!ok(i)) return;
    q->e[i].used = 0;
    if (q->running == i) q->running = -1;
}

void runq_set_high(struct runq *q, int i, int high) { if (ok(i)) q->e[i].high = high ? 1 : 0; }

void runq_block(struct runq *q, int i, uint64_t wake_at)
{
    if (!ok(i) || !q->e[i].used) return;
    q->e[i].blocked = 1;
    q->e[i].wake_at = wake_at;
}

void runq_wake(struct runq *q, int i) { if (ok(i)) q->e[i].blocked = 0; }

static int ready(const struct runq_entry *e, uint64_t now)
{
    return e->used && (!e->blocked || e->wake_at <= now);
}

// The next ready entry of a class after the one that ran last (-1 = none).
static int next_of(const struct runq *q, int high, uint64_t now)
{
    for (int k = 1; k <= RUNQ_MAX; k++) {
        int i = (q->last[high] + k) % RUNQ_MAX;
        if (i != q->running && q->e[i].high == high && ready(&q->e[i], now)) return i;
    }
    return -1;
}

int runq_pick(struct runq *q, uint64_t now)
{
    int hi = next_of(q, 1, now), lo = next_of(q, 0, now);
    int pick = -1;
    q->floor = 0;
    if (lo < 0) q->low_since = 0;
    else if (!q->low_since) q->low_since = now ? now : 1;
    if (hi >= 0 && lo >= 0 && now - q->low_since >= RUNQ_STARVE_US) {
        pick = lo; q->floor = 1; q->floors++;
    } else if (hi >= 0) pick = hi;
    else pick = lo;
    q->running = pick;
    if (pick < 0) return -1;
    struct runq_entry *e = &q->e[pick];
    e->blocked = 0;
    e->turns++;
    q->last[e->high] = pick;
    q->turn_t0 = now;
    if (!e->high && next_of(q, 0, now) < 0) q->low_since = 0;     // every ready low entry has its turn now
    return pick;
}

uint64_t runq_deadline(const struct runq *q, uint64_t now)
{
    if (q->running < 0) return RUNQ_NEVER;
    const struct runq_entry *r = &q->e[q->running];
    uint64_t t = RUNQ_NEVER;
    if (!r->high) {
        if (q->floor) return q->turn_t0 + RUNQ_FLOOR_US;
        // a low entry runs until a high one is ready again
        for (int i = 0; i < RUNQ_MAX; i++) {
            const struct runq_entry *e = &q->e[i];
            if (i == q->running || !e->used || !e->high) continue;
            if (!e->blocked) return now;
            if (e->wake_at < t) t = e->wake_at;
        }
        return t;
    }
    // a high entry runs until it stops by itself, unless low entries would starve
    for (int i = 0; i < RUNQ_MAX; i++) {
        const struct runq_entry *e = &q->e[i];
        if (i == q->running || !e->used || e->high) continue;
        uint64_t since = q->low_since;
        if (!e->blocked) { if (!since) since = now; }
        else if (e->wake_at == RUNQ_NEVER) continue;
        else if (!since || e->wake_at > since) since = e->wake_at > now ? e->wake_at : (since ? since : now);
        if (since + RUNQ_STARVE_US < t) t = since + RUNQ_STARVE_US;
    }
    return t;
}

void runq_stopped(struct runq *q, uint64_t now, int preempted)
{
    if (q->running < 0) return;
    struct runq_entry *e = &q->e[q->running];
    e->run_us += now - q->turn_t0;
    if (preempted) q->preempts++;
    if (q->floor) q->low_since = 0;          // the floor was paid: the 20 ms start again
    q->floor = 0;
    q->running = -1;
}

uint64_t runq_next_wake(const struct runq *q)
{
    uint64_t t = RUNQ_NEVER;
    for (int i = 0; i < RUNQ_MAX; i++)
        if (q->e[i].used && q->e[i].blocked && q->e[i].wake_at < t) t = q->e[i].wake_at;
    return t;
}
