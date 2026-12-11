// test_evq.c - host test of the program event queue overflow policy
// (src/kernel/evq.c). A program that reads its events slowly (or not at
// all for a while) must still end up with the right held keys/buttons, the
// latest axis values, every lifecycle event in order, and a tracked index
// (loader.c's SUSPENDING) that follows its event. GPL-2.0-or-later (this project).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "evq.h"

#define CAP 128
static struct pin_event q[CAP];
static int h, t;
static struct evq_stats st;

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static int push(int type, int dev, int code, int value, int *track)
{
    struct pin_event e = { .type = (uint16_t)type, .device = (uint16_t)dev, .code = (uint16_t)code, .value = value };
    static uint64_t now;
    e.time_us = ++now;
    return evq_push(q, CAP, &h, &t, &e, &st, track);
}
static int used(void) { return (t - h + CAP) % CAP; }
static int pop(struct pin_event *o)
{
    if (h == t) return 0;
    *o = q[h];
    h = (h + 1) % CAP;
    return 1;
}
static void reset(void) { h = t = 0; memset(&st, 0, sizeof st); }

// ---- directed ----
static void t_axis_merge(void)
{
    reset();
    for (int i = 0; i < CAP - 1; i++) push(PIN_EV_PAD_AXIS, 1, i % 4, i, 0);
    CHECK(used() == CAP - 1, "queue full");
    int r = push(PIN_EV_PAD_AXIS, 1, 2, 9999, 0);
    CHECK(r == 1 && st.merged == 1 && used() == CAP - 1, "axis merges into the queued one (r %d merged %u)", r, st.merged);
    r = push(PIN_EV_KEY_UP, 0, 4, 0, 0);
    CHECK(r == 1 && st.pruned > 0, "a key-up makes room by pruning superseded axes (r %d pruned %u)", r, st.pruned);
    struct pin_event e, last = { 0 };
    int last_ax2 = -1;
    while (pop(&e)) { if (e.type == PIN_EV_PAD_AXIS && e.code == 2) last_ax2 = e.value; last = e; }
    CHECK(last.type == PIN_EV_KEY_UP && last.code == 4, "key-up delivered last");
    CHECK(last_ax2 == 9999, "latest axis value survives (%d)", last_ax2);
}

static void t_taps_coalesce(void)
{
    reset();
    for (int i = 0; i < (CAP - 1) / 2; i++) { push(PIN_EV_KEY_DOWN, 0, 4 + i % 20, 0, 0); push(PIN_EV_KEY_UP, 0, 4 + i % 20, 0, 0); }
    push(PIN_EV_KEY_DOWN, 0, 40, 0, 0);                    // fills it (127)
    CHECK(used() == CAP - 1, "full of taps");
    int r = push(PIN_EV_KEY_DOWN, 0, 41, 0, 0);
    CHECK(r == 1 && st.coalesced == 2, "oldest tap coalesced (r %d, coalesced %u)", r, st.coalesced);
    r = push(PIN_EV_KEY_UP, 0, 41, 0, 0);
    CHECK(r >= 0 && st.lost == 0, "key-up still queued");
    int held[256] = { 0 };
    struct pin_event e;
    while (pop(&e)) {
        if (e.type == PIN_EV_KEY_DOWN) held[e.code] = 1;
        if (e.type == PIN_EV_KEY_UP) held[e.code] = 0;
    }
    for (int k = 0; k < 256; k++) CHECK(held[k] == (k == 40), "held state of key %d", k);
}

static void t_track(void)
{
    reset();
    for (int i = 0; i < 100; i++) push(PIN_EV_PAD_AXIS, 1 + i % 2, i % 6, i, 0);   // superseded axes
    int before = t, track = -1;
    push(PIN_EV_SUSPENDING, 0, 0, 0, &track);
    track = before;
    for (int i = 0; i < 200; i++) push(i % 2 ? PIN_EV_KEY_UP : PIN_EV_KEY_DOWN, 0, 10, 0, &track);
    CHECK(track >= 0 && q[track].type == PIN_EV_SUSPENDING, "tracked index follows SUSPENDING (%d: type %d)",
          track, track >= 0 ? q[track].type : -1);
    // reading it makes the index stale -> not pending (loader's ev_pending)
    struct pin_event e;
    while (pop(&e) && e.type != PIN_EV_SUSPENDING) { }
    push(PIN_EV_KEY_DOWN, 0, 11, 0, &track);
    int pend = track >= 0 && (track - h + CAP) % CAP < used();
    CHECK(!pend, "read SUSPENDING is no longer pending");
    // new event lands at the old tail even when the queue was compacted
    reset();
    for (int i = 0; i < CAP - 1; i++) push(PIN_EV_PAD_AXIS, 1, i % 3, i, 0);
    before = t;
    int r = push(PIN_EV_QUIT_REQUEST, 0, 0, 5000, 0);
    CHECK(r == 1 && q[before].type == PIN_EV_QUIT_REQUEST, "compacted push lands at the old tail");
}

// ---- random: a slow reader against a noisy input stream ----
static void t_random(unsigned seed)
{
    reset();
    srand(seed);
    int truth_key[256] = { 0 }, truth_btn[5][32] = { { 0 } }, truth_ax[5][8];
    int seen_key[256] = { 0 }, seen_btn[5][32] = { { 0 } }, seen_ax[5][8];
    for (int d = 0; d < 5; d++) for (int a = 0; a < 8; a++) truth_ax[d][a] = seen_ax[d][a] = 0;
    int life_sent = 0, life_seen = 0, track = -1, track_val = -1;
    for (int step = 0; step < 200000; step++) {
        int k = rand() % 100;
        if (k < 30) {                                       // keyboard
            int c = 4 + rand() % 40;
            truth_key[c] ^= 1;
            push(truth_key[c] ? PIN_EV_KEY_DOWN : PIN_EV_KEY_UP, 0, c, 0, &track);
        } else if (k < 35) {                                // key repeat of a held key
            int c = 4 + rand() % 40;
            if (truth_key[c]) push(PIN_EV_KEY_DOWN, 0, c, 1 + rand() % 5, &track);
        } else if (k < 50) {                                // pad buttons
            int d = 1 + rand() % 4, b = rand() % 16;
            truth_btn[d][b] ^= 1;
            push(PIN_EV_PAD_BUTTON, d, b, truth_btn[d][b], &track);
        } else if (k < 85) {                                // axes (bursty)
            int d = 1 + rand() % 4, a = rand() % 6, v = rand() % 65536 - 32768;
            truth_ax[d][a] = v;
            push(PIN_EV_PAD_AXIS, d, a, v, &track);
        } else if (k < 88) {
            push(rand() % 2 ? PIN_EV_NET_CHANGED : PIN_EV_CARD_CHANGED, 0, 0, rand() % 4, &track);
        } else if (k < 89) {                                // lifecycle: must all arrive, in order
            int before = t;
            if (push(PIN_EV_RESUMED, 0, 0, life_sent, &track) >= 0) {
                if (track < 0 || track_val < 0) { track = before; track_val = life_sent; }
            }
            life_sent++;
        } else {                                            // the program reads (sometimes not for long)
            int nread = rand() % 10 == 0 ? 0 : rand() % 6;
            struct pin_event e;
            for (int i = 0; i < nread && pop(&e); i++) {
                if (e.type == PIN_EV_KEY_DOWN && e.value == 0) seen_key[e.code] = 1;
                if (e.type == PIN_EV_KEY_UP) seen_key[e.code] = 0;
                if (e.type == PIN_EV_PAD_BUTTON) seen_btn[e.device][e.code] = e.value;
                if (e.type == PIN_EV_PAD_AXIS) seen_ax[e.device][e.code] = e.value;
                if (e.type == PIN_EV_RESUMED) {
                    if (e.value != life_seen) { CHECK(0, "lifecycle order: got %d want %d", e.value, life_seen); return; }
                    if (e.value == track_val) { track = -1; track_val = -1; }
                    life_seen++;
                }
            }
        }
        if (track >= 0 && track_val >= 0 && (q[track].type != PIN_EV_RESUMED || q[track].value != track_val)) {
            CHECK(0, "seed %u step %d: tracked index lost its event", seed, step);
            return;
        }
    }
    struct pin_event e;                                     // drain
    while (pop(&e)) {
        if (e.type == PIN_EV_KEY_DOWN && e.value == 0) seen_key[e.code] = 1;
        if (e.type == PIN_EV_KEY_UP) seen_key[e.code] = 0;
        if (e.type == PIN_EV_PAD_BUTTON) seen_btn[e.device][e.code] = e.value;
        if (e.type == PIN_EV_PAD_AXIS) seen_ax[e.device][e.code] = e.value;
        if (e.type == PIN_EV_RESUMED) life_seen++;
    }
    int bk = 0, bb = 0, ba = 0;
    for (int c = 0; c < 256; c++) bk += seen_key[c] != truth_key[c];
    for (int d = 1; d < 5; d++) for (int b = 0; b < 16; b++) bb += seen_btn[d][b] != truth_btn[d][b];
    for (int d = 1; d < 5; d++) for (int a = 0; a < 6; a++) ba += seen_ax[d][a] != truth_ax[d][a];
    CHECK(bk + bb + ba == 0, "seed %u: states differ after drain: keys %d buttons %d axes %d", seed, bk, bb, ba);
    CHECK(life_seen == life_sent, "seed %u: lifecycle events %d of %d", seed, life_seen, life_sent);
    CHECK(st.lost == 0, "seed %u: lost %u", seed, st.lost);
    printf("  seed %u: merged %u pruned %u coalesced %u dropped %u lost %u\n", seed, st.merged, st.pruned, st.coalesced,
           st.dropped, st.lost);
}

int main(void)
{
    t_axis_merge();
    t_taps_coalesce();
    t_track();
    for (unsigned s = 1; s <= 8; s++) t_random(s);
    if (fails) { printf("%d failure(s)\n", fails); return 1; }
    printf("event queue: all passed\n");
    return 0;
}
