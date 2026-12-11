// smp.h - SMP stage 1: cores 1 to 3 up and idle (docs/smp-design.md).
// Build flag USE_SMP (default 0). GPL-2.0-or-later.
#ifndef SMP_H
#define SMP_H
#include <stdint.h>

#define SMP_CORES 4

struct cpu {                    // one cache line per core (TPIDR_EL2 points here)
    uint32_t id;
    volatile uint32_t alive;    // set by the core once its MMU is on
    volatile uint64_t wakes;    // WFE wake-ups (core 0's SEVs): proof of life
    volatile uint64_t job;      // smp_run_on: a function for an idle core to run (0 = none)
    uint64_t jobs;              // jobs it ran
    uint64_t _pad[4];
};
extern struct cpu smp_cpu[SMP_CORES];

// Core 0, once at boot (after the MMU, the HVS and bgsched_init): release
// cores 1-3 and wait up to 100 ms each. Returns how many came up (0 when
// USE_SMP is off or mmu_enable_secondary is missing).
int smp_init(void);
// "[{"alive":1,"wakes":N,"jobs":N}, ...]" for /v1/perf; with USE_SMP=2,
// core 0's entry also has "chores" (chore.h) and the boot self-test.
int smp_cores_json(char *out, int n);

// An idle secondary core (1..3) runs fn once, from its WFE loop, on its own
// stack. 0 = posted, -1 = not up or still busy with the last one.
int smp_run_on(uint32_t core, void (*fn)(void));

// SMP stage 2 hand-over (USE_SMP=2; docs/smp.md "The shape"). Called once by
// kernel_main on core 0 after smp_init: the caller's context (the kernel
// main thread: the loader, the ABI, the shell, games) carries on on core 1,
// and core 0 enters the chore loop for good. Returns 1 on core 1 after a
// hand-over, 0 (still on core 0, nothing changed) when off or core 1 is down.
// Also starts a lock / seqlock self-test on cores 2 and 3 (/v1/perf).
int smp_handover(void);

#endif
