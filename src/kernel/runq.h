// runq.h - whose turn it is on a shared core (core 3). GPL-2.0-or-later. Agent D.
//
// docs/smp-foreground.md, "Core 3 takes turns". The entries are contexts:
// the system context (dashboard, screensaver, modal app) and the worker
// contexts placed on the core. An entry is HIGH when the program that owns
// it is the one in front, LOW otherwise.
//
//   - A ready high entry runs before any low one.
//   - Low entries get all the time the high ones spend waiting, and a
//     floor: ready for RUNQ_STARVE_US without a turn, one of them gets
//     RUNQ_FLOOR_US. Low priority is never a pause.
//   - Entries of one class take turns in order, starting after the one
//     that ran last. Between equals nothing is preempted.
//
// This file is policy only (no registers, no timers), so the host test
// drives it with a made-up clock. The caller owns the contexts and the
// timer, and preempts only a context that is running its own program's
// code.
#ifndef RUNQ_H
#define RUNQ_H
#include <stdint.h>

#define RUNQ_MAX       9            // the system context + the 8 worker slots of one core
#define RUNQ_STARVE_US 20000
#define RUNQ_FLOOR_US  1000
#define RUNQ_NEVER     UINT64_MAX

struct runq_entry {
    uint8_t  used, high, blocked;
    uint64_t wake_at;               // blocked: ready again at this time (RUNQ_NEVER = only when woken)
    uint64_t turns, run_us;         // counters
};
struct runq {
    struct runq_entry e[RUNQ_MAX];
    int      last[2];               // per class (0 low, 1 high): the entry that ran last
    uint64_t low_since;             // a low entry has been ready and not run since then (0 = none waiting)
    int      running;               // -1 = idle
    uint8_t  floor;                 // the running turn is a floor turn
    uint64_t turn_t0;
    uint64_t floors, preempts;      // counters
};

void runq_init(struct runq *q);
void runq_add(struct runq *q, int i, int high);       // a new, ready entry
void runq_remove(struct runq *q, int i);
void runq_set_high(struct runq *q, int i, int high);  // the program in front changed
void runq_block(struct runq *q, int i, uint64_t wake_at);
void runq_wake(struct runq *q, int i);

// The scheduler loop: which entry runs now (-1 = none: sleep until
// runq_next_wake). Marks it running.
int  runq_pick(struct runq *q, uint64_t now);
// While `running` runs: the time at which the caller must interrupt it and
// pick again (RUNQ_NEVER = no timer needed).
uint64_t runq_deadline(const struct runq *q, uint64_t now);
// The running entry stopped (yielded, blocked, finished or was preempted).
void runq_stopped(struct runq *q, uint64_t now, int preempted);
// Idle: the earliest time a blocked entry becomes ready (RUNQ_NEVER = none).
uint64_t runq_next_wake(const struct runq *q);
#endif
