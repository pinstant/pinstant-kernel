// wreq.h - worker requests (WRQ1, pin_req.h, docs/worker-requests.md). GPL-2.0-or-later.
//
// Workers post requests; core 0's chore loop carries them out ("wreq"
// step) and posts the answers back. wreq.c is the queue and the worker-side
// table (host-tested, test/wreq_host); wreq_sys.c carries the ops out with
// the owner's permissions and sandbox (kernel only).
//
// Memory: a request is copied into a kernel slot at submit, its output
// waits in kernel memory until finish() copies it into the program. Core 0
// never touches program memory, so a paused, frozen or exiting owner can't
// leave it a dangling pointer.
#ifndef WREQ_H
#define WREQ_H
#include <stdint.h>
#include "pin_req.h"
#include "pin_abi.h"
struct prog;

#define WREQ_SLOTS        32        // the console's queue
#define WREQ_PER_OWNER    16        // tickets one program may hold (pin_req_caps.max_pending)
#define WREQ_BUDGET_US    400       // core 0 time per chore pass (at least one op always runs)
#define WREQ_RETRY_US     250       // a would-block op is looked at again this often
#define WREQ_WAIT_SLICE   2000      // a sleeping worker re-checks this often (us) whatever happens
#define WREQ_RESOLVE_US   10000000  // RESOLVE's default deadline
#define WREQ_RANDOM_MAX   4096
#define WREQ_SUSP_MAX     48         // PIN_REQ_SUSPEND_LIST entries per request (ABI_SUSP_CAP)

enum { WREQ_FREE, WREQ_QUEUED, WREQ_RUNNING, WREQ_DONE, WREQ_COLLECT };

struct wreq_slot {
    uint32_t state, gen;
    uint32_t orphan;                // nobody will collect it: core 0 drops what it left and frees it
    uint32_t owner_dead;            // the owner was torn down: free without touching subsystems
    uint32_t sleeping;              // its context sleeps in wait()
    struct prog *owner;
    unsigned ctx;                   // 0 main, 1..16 worker
    uint64_t deadline;              // would-block ops: answer by then (clock us)
    uint64_t next_try;              // a would-block op is not looked at before then
    struct pin_req r;               // the copy (str/data point nowhere: use str/buf)
    char str[PIN_REQ_MAX_STR + 1];
    uint8_t *buf;                   // r.len bytes: WRITE/SEND input, READ/RECV/RANDOM output
    int64_t result;
    int64_t aux;                    // op state: bytes moved so far, a lookup handle + 1
    uint32_t out_len;               // bytes finish() copies out
    union { struct pin_stat st; struct pin_dirent de; uint32_t ip; int64_t t; } out;
};

// What an op execution says (wreq_exec, core 0).
enum {
    WREQ_X_DONE,        // result (and output) set
    WREQ_X_AGAIN,       // progress made, more to do: run again next pass
    WREQ_X_BLOCKED,     // would block: result holds the would-block answer; retried until the deadline
    WREQ_X_BUSY,        // the subsystem's lock is taken: next pass
};

// ---- the platform (wreq_sys.c on the console, the fixture in host tests) ----
int  wreq_exec(struct wreq_slot *s, uint64_t now);  // core 0, no wreq lock held
int  wreq_drop(struct wreq_slot *s);                // core 0: a cancelled op's leftovers (a lookup); WREQ_X_BUSY or DONE
void wreq_sys_owner_gone(struct prog *p);           // teardown: close the files its requests opened
void wreq_kick(void);                               // wake core 0 (SEV)

// ---- the queue ----
const struct pin_req_api *wreq_table(uint32_t size);
void wreq_chore(void);                              // core 0's "wreq" step
void wreq_owner_gone(struct prog *p);               // abi_teardown, before netabi_release
void wreq_context_gone(unsigned ctx);               // a worker ends (appthreads worker_exit)
uint32_t wreq_active(void);                         // queued + running ops (perf/tests)
#endif
