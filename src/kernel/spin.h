// spin.h - spinlocks for SMP stage 2 (docs/smp.md, "Locking rules"). GPL-2.0-or-later.
//
// The subsystem locks, in the order they must be taken:
//
//   L_FG -> L_NET -> L_FS -> L_USB -> L_AUD -> L_GRES -> L_GPU -> L_MBOX -> L_HEAP -> L_LOG
//
// L_FG: the foreground kernel (fg.h, docs/smp-foreground.md): everything a
// program's system call touches that has no lock of its own. Taken only
// through fg_enter (it is re-entrant per core there), always first, never
// by core 0's chores.
// L_NET: lwIP, GENET, nsock/netabi and the Wi-Fi/BT drivers (one lock: the
// Wi-Fi netif feeds lwIP and lwIP sends through it). NET comes first because
// network handlers write files (pinctl put/deploy, the HTTP client's
// downloads) and Wi-Fi reads its firmware; file code never calls the network.
// L_GRES: per-program GPU resource tables/admission; L_GPU: short CL engine
// register/state transitions (never a wait for GPU completion).
// L_USB: the xHCI and input devices (input polling, gamepad.c, and FatFs on
// the USB system drive through sysdrive_disk_*). L_MBOX: the VideoCore
// property mailbox (mb.c).
//
// - Taking a lock while holding one of the same or a later rank is a bug.
//   SPIN_CHECK builds count it and return without deadlocking where they
//   can (recursion). L_MBOX, L_HEAP and L_LOG are leaves.
// - A lock an IRQ handler also takes (L_AUD, L_LOG) is taken with
//   spin_lock_irqsave, so the IRQ never spins on a lock its own core holds.
//   L_MBOX too: a microapp tick runs from an IRQ and may reach the mailbox.
// - Holds are short and bounded, and nobody waits on the other core while
//   holding one. Holds over SPIN_SLOW_US are counted per lock (/v1/perf).
// - Every lock records its owner core, so a force-close can drop what a
//   torn-down program's core held (spin_release_core).
//
// Until spin_go_live() (the stage 2 hand-over; never in USE_SMP < 2 builds)
// only core 0 runs and every call is a load and a branch. That also keeps
// the exclusives away from the MMU-off boot (they need cacheable memory).
//
// Target: LDAXR/STXR (the A72 is ARMv8.0: no LSE), WFE while it's taken,
// STLR + SEV to release. HOST builds use the compiler's atomics, so the
// host test can run two threads as two cores.
#ifndef SPIN_H
#define SPIN_H
#include <stdint.h>

enum spin_rank { SPIN_FG, SPIN_NET, SPIN_FS, SPIN_USB, SPIN_AUD, SPIN_GRES, SPIN_GPU, SPIN_MBOX, SPIN_HEAP, SPIN_LOG, SPIN_N };

struct spin {
    volatile uint32_t v;            // 0 free, else owner core + 1
    uint32_t rank;
    const char *name;
    uint64_t t0;                    // when it was taken (ticks)
    uint32_t max_us;                // longest hold
    uint32_t slow;                  // holds over SPIN_SLOW_US
    uint32_t taken;                 // times taken
    volatile uint32_t fg_waiting;   // the foreground core is spinning for it (spin_fg_wants)
    volatile uint64_t fg_t;         // when the foreground core last had to wait for it (ticks)
    uint32_t _pad[2];
} __attribute__((aligned(64)));     // one cache line each

extern struct spin spin_locks[SPIN_N];
#define L_FG   (&spin_locks[SPIN_FG])
#define L_FS   (&spin_locks[SPIN_FS])
#define L_USB  (&spin_locks[SPIN_USB])
#define L_NET  (&spin_locks[SPIN_NET])
#define L_AUD  (&spin_locks[SPIN_AUD])
#define L_GPU  (&spin_locks[SPIN_GPU])
#define L_GRES (&spin_locks[SPIN_GRES])
#define L_MBOX (&spin_locks[SPIN_MBOX])
#define L_HEAP (&spin_locks[SPIN_HEAP])
#define L_LOG  (&spin_locks[SPIN_LOG])

#define SPIN_SLOW_US 2000
#define SPIN_CORES 4

extern volatile uint32_t spin_live;            // set once by spin_go_live()
extern uint32_t spin_violations;               // order / recursion / foreign unlock (SPIN_CHECK)

// The foreground core is waiting for l right now (a background holder can
// end its work early), and how long ago (us) it last had to wait for it.
static inline int spin_fg_waiting(const struct spin *l) { return l->fg_waiting != 0; }
uint64_t spin_fg_idle_us(const struct spin *l);
void spin_go_live(void);                       // core 0, at the hand-over, before core 1 runs kernel code
void spin_lock(struct spin *l);
int  spin_trylock(struct spin *l);             // 1 = taken
void spin_unlock(struct spin *l);
uint64_t spin_lock_irqsave(struct spin *l);    // masks IRQs on this core first; returns the old DAIF
// Bounded: gives up after `us` and returns 0 (then don't unlock). For the
// log and the panic path, which must never wait forever on a core that hung
// holding it; the caller writes without the lock.
int  spin_lock_for(struct spin *l, uint32_t us);
// This core's IRQ mask, for callers that pair it with spin_lock_for.
uint64_t spin_irq_save(void);                  // masks IRQs, returns the old DAIF
void spin_irq_restore(uint64_t daif);
void spin_unlock_irqrestore(struct spin *l, uint64_t daif);
int  spin_held_by_me(const struct spin *l);
int  spin_release_core(uint32_t core);         // force-close: drop every lock `core` holds; returns how many
int  spin_json(char *out, int n);              // {"fs":{"taken":..,"max_us":..,"slow":..},...,"violations":N}

// This core's number (0..3). HOST: the test sets spin_host_core per thread.
#ifdef HOST
extern _Thread_local uint32_t spin_host_core;
static inline uint32_t smp_core_id(void) { return spin_host_core; }
#else
static inline uint32_t smp_core_id(void)
{
    uint64_t m;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    return (uint32_t)(m & 3);
}
#endif

// The core the foreground thread of control runs on. 1 since the stage 2
// hand-over; with the dashboard on core 3 (docs/smp-foreground.md) the
// thread hops between 1 (a game) and 3 (the system side), and this follows.
// "Am I the foreground?" is asked with this, never with a literal 1.
extern volatile uint32_t spin_fg_core;
static inline int smp_on_fg_core(void) { return smp_core_id() == spin_fg_core; }

// Debug: a module owned by one core asserts it at its entry points.
#ifdef SPIN_CHECK
void spin_wrong_core(const char *what, uint32_t want);
#define assert_core(n, what) do { if (spin_live && smp_core_id() != (n)) spin_wrong_core(what, n); } while (0)
#else
#define assert_core(n, what) do { } while (0)
#endif

#endif
