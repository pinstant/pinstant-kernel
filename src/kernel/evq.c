// evq.c - see evq.h. GPL-2.0-or-later (this project).
//
// A full queue used to drop the new event, key-ups included, so libpin's
// held-key state drifted and keys stuck. Now, when full:
//   1. a new axis / mouse move / key repeat merges into a queued one of the
//      same pad axis / mouse / key (latest value wins; moves add up);
//   2. queued axis / move / repeat events superseded by a newer one of the
//      same kind (a move's delta is added to the newer one), and older
//      duplicates of CARD_CHANGED / NET_CHANGED, go: no state is lost;
//   3. the oldest key repeat or mouse move;
//   4. the oldest pair of opposite transitions of one key or button (down
//      then up = a tap, up then down = still held) goes as a pair, so the
//      held state a program builds from events stays exact;
//   5. the oldest axis event (that axis then misses its latest position);
//   6. only if none of that frees a slot is the new event not queued:
//      counted as dropped (axis, move, repeat) or lost (anything else).
#include <string.h>
#include "evq.h"

#define EVQ_MAXLIN 512

static int is_transition(const struct pin_event *e)
{
    return (e->type == PIN_EV_KEY_DOWN && e->value == 0) || e->type == PIN_EV_KEY_UP ||
           e->type == PIN_EV_PAD_BUTTON || e->type == PIN_EV_MOUSE_BUTTON;
}
static int is_down(const struct pin_event *e)
{
    return e->type == PIN_EV_KEY_DOWN || ((e->type == PIN_EV_PAD_BUTTON || e->type == PIN_EV_MOUSE_BUTTON) && e->value);
}
static int is_droppable(const struct pin_event *e)
{
    return e->type == PIN_EV_PAD_AXIS || e->type == PIN_EV_MOUSE_MOVE || (e->type == PIN_EV_KEY_DOWN && e->value > 0);
}
static int is_status(const struct pin_event *e)
{
    return e->type == PIN_EV_CARD_CHANGED || e->type == PIN_EV_NET_CHANGED;
}
// Same key / button (transitions) or same axis / mouse / repeating key (droppables).
static int same_source(const struct pin_event *a, const struct pin_event *b)
{
    if (a->device != b->device) return 0;
    if (is_transition(a) && is_transition(b)) {
        int ka = a->type == PIN_EV_KEY_UP ? PIN_EV_KEY_DOWN : a->type;
        int kb = b->type == PIN_EV_KEY_UP ? PIN_EV_KEY_DOWN : b->type;
        return ka == kb && a->code == b->code;
    }
    if (is_droppable(a) && is_droppable(b) && a->type == b->type)
        return a->type == PIN_EV_MOUSE_MOVE || a->code == b->code;
    return 0;
}

static struct pin_event lin[EVQ_MAXLIN];
static int nlin;
static uint8_t gone[EVQ_MAXLIN];

static int prune_superseded(struct evq_stats *st)
{
    int freed = 0;
    for (int i = 0; i < nlin; i++) {
        if (gone[i]) continue;
        if (is_droppable(&lin[i])) {
            for (int j = i + 1; j < nlin; j++) {
                if (gone[j] || !same_source(&lin[i], &lin[j])) continue;
                if (lin[i].type == PIN_EV_MOUSE_MOVE) { lin[j].value += lin[i].value; lin[j].value2 += lin[i].value2; }
                gone[i] = 1; freed++; st->pruned++;
                break;
            }
        } else if (is_status(&lin[i])) {
            for (int j = i + 1; j < nlin; j++)
                if (!gone[j] && lin[j].type == lin[i].type) { gone[i] = 1; freed++; st->pruned++; break; }
        }
    }
    return freed;
}

static int coalesce_pair(struct evq_stats *st)
{
    for (int i = 0; i < nlin; i++) {
        if (gone[i] || !is_transition(&lin[i])) continue;
        for (int j = i + 1; j < nlin; j++) {
            if (gone[j] || !is_transition(&lin[j]) || !same_source(&lin[i], &lin[j])) continue;
            if (is_down(&lin[i]) == is_down(&lin[j])) break;      // not opposite: leave this key alone
            gone[i] = gone[j] = 1;
            st->coalesced += 2;
            return 2;
        }
    }
    return 0;
}

// axes = 0: repeats and mouse moves only (losing one changes no state);
// axes = 1: also an axis (its latest position is lost: last resort).
static int drop_oldest_droppable(struct evq_stats *st, int axes)
{
    for (int i = 0; i < nlin; i++)
        if (!gone[i] && is_droppable(&lin[i]) && (axes || lin[i].type != PIN_EV_PAD_AXIS)) {
            gone[i] = 1; st->dropped++; return 1;
        }
    return 0;
}

int evq_push(struct pin_event *q, int cap, int *h, int *t, const struct pin_event *e, struct evq_stats *st, int *track)
{
    int n = (*t + 1) % cap;
    if (n != *h) {
        q[*t] = *e;
        *t = n;
        return 0;
    }
    // full: try to merge first (no reshuffle)
    if (is_droppable(e)) {
        for (int i = (*t + cap - 1) % cap; ; i = (i + cap - 1) % cap) {      // newest first
            struct pin_event *x = &q[i];
            if (same_source(x, e)) {
                if (e->type == PIN_EV_MOUSE_MOVE) { x->value += e->value; x->value2 += e->value2; }
                else x->value = e->value;
                x->time_us = e->time_us;
                x->mods = e->mods;
                st->merged++;
                return 1;
            }
            if (i == *h) break;
        }
    }
    if (cap > EVQ_MAXLIN) { st->lost++; return -1; }
    nlin = 0;
    int tracked = -1;                                    // position of *track in lin[]
    for (int i = *h; i != *t; i = (i + 1) % cap) {
        if (track && *track == i) tracked = nlin;
        lin[nlin++] = q[i];
    }
    memset(gone, 0, (size_t)nlin);
    int freed = prune_superseded(st);
    if (!freed) freed = drop_oldest_droppable(st, 0);
    if (!freed) freed = coalesce_pair(st);
    if (!freed) freed = drop_oldest_droppable(st, 1);
    if (!freed) {
        if (is_droppable(e)) st->dropped++;              // the new one was the least valuable
        else st->lost++;
        return -1;
    }
    // Write the kept events back so they END just before the old tail and
    // the new event lands AT the old tail: the newest events keep their
    // indices, and a caller that noted the tail before pushing (loader.c:
    // susp_evidx) has the new event's index.
    int k = 0;
    for (int i = 0; i < nlin; i++) k += !gone[i];
    int pos = (*t - k + cap) % cap;
    *h = pos;
    if (track && *track >= 0) *track = -1;
    for (int i = 0; i < nlin; i++) {
        if (gone[i]) continue;
        if (i == tracked) *track = pos;
        q[pos] = lin[i];
        pos = (pos + 1) % cap;
    }
    q[pos] = *e;                                         // pos == old *t
    *t = (pos + 1) % cap;
    return 1;
}
