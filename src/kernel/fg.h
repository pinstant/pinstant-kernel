// fg.h - the foreground lock (docs/smp-foreground.md). GPL-2.0-or-later. Agent D.
//
// The program on core 1 (the game) and the program on core 3 (the
// dashboard) both make system calls. Files, the network, sound, the GPU
// queue, the mailbox, the heap and the log have locks of their own
// (spin.h). Everything else a system call touches - the program table, the
// loader, display planes, input, the mini-dash, HVS lists, settings - was
// written for one caller at a time, and L_FG keeps it so: a core holds it
// exactly while it runs foreground kernel code.
//
//   - Every slot of the system-call table goes through a generated stub
//     (abi_stubs.S, tools/gen_abi_stubs.py): fg_enter, the call, fg_leave.
//   - It is re-entrant per core: a callback into the program from inside a
//     call (main_call dispatch) may make system calls.
//   - It is never held across a wait. A wait releases it whole and takes it
//     again (fg_wait_begin / fg_wait_end), and so does every context switch
//     (the depth belongs to the context, not the core).
//   - It is first in the lock order. Core 0's chores never take it.
//   - Interrupt handlers that touch foreground state use fg_try_enter and
//     come back later when it is busy; they never wait for it.
//
// Until fg_go_live() every call is a load and a branch, and nothing else
// changes: builds without the second foreground core never call it.
#ifndef FG_H
#define FG_H
#include <stdint.h>

void fg_go_live(void);              // once, before a second core runs foreground code (after spin_go_live)
void fg_go_off(void);               // duo.c: back to one foreground core (nobody holds it)
int  fg_live(void);

void fg_enter(void);                // take it (or go one deeper on the core that has it)
void fg_leave(void);
int  fg_try_enter(void);            // 1 = entered (then fg_leave), 0 = another core has it
unsigned fg_depth(void);            // how deep this core is in (0 = not held by it)

// A wait, or a switch to another context: give it up whole, however deep.
// Returns the depth to pass to fg_wait_end when this context runs again.
unsigned fg_wait_begin(void);
void fg_wait_end(unsigned depth);

// Counters for /v1/perf and the tests.
struct fg_stats {
    uint64_t enters, nested, waits, try_fail, contended;
    uint32_t violations;            // leave without holding it, wait_end while holding it (SPIN_CHECK builds count; all builds refuse)
};
extern struct fg_stats fg_stats;
int fg_json(char *out, int n);
#endif
