// chore.h - core 0's chore loop for SMP stage 2 (docs/smp.md). GPL-2.0-or-later.
//
// After the hand-over (USE_SMP=2) core 0 runs chore_loop() for good: the
// system chores that pump() runs at the game's pause points today (audio,
// net + remote tools, Wi-Fi/BT, storage + appmgr jobs, sysboot/RNG, the
// watchdog feed) move here one by one (docs/smp.md "Order of work"). Each is
// a step: a bounded function, timed, and taking its own subsystem lock.
//
// Core 0 tells the foreground what changed through the chore status (a
// seqlock, one writer); pump() on core 1 turns the differences into the
// events programs get today (NET_CHANGED, JOB_DONE, CARD_*).
#ifndef CHORE_H
#define CHORE_H
#include <stdint.h>

struct chore_status {
    volatile uint32_t seq;          // seqlock (smpcall.h): odd while core 0 writes
    uint32_t net_changes;           // +1 each time the net pump reports a change ...
    int32_t  net_flags;             // ... and the flags it reported (PIN_NET_*)
    uint32_t job_done;              // +1 per finished appmgr job ...
    int32_t  job_rc;                // ... and its result
    uint32_t storage_gen;           // storage_generation()
    int32_t  storage_state;         // storage_state()
    int32_t  storage_mounted;       // storage_mounted()
    int32_t  storage_progress;      // storage_progress() (< 0: no job)
    uint32_t wifi_state;            // for sysui (🟫G)
    uint32_t passes;                // chore passes so far (as of this write)
};

// Writer side (core 0, inside a step): open, change fields, close.
void chore_status_begin(void);
struct chore_status *chore_status_w(void);   // only between begin and end
void chore_status_end(void);
// Reader side (core 1): a consistent copy.
void chore_status_read(struct chore_status *out);

// Which chores have moved to core 0 (docs/smp.md "Order of work"). A
// chore's frame function, when called on the foreground (pump() and the
// wait loops in guest.c, scrsave.c, watch.c, games.c, recovery.c), returns at
// once for a moved chore: core 0 runs it. One line at the top of each:
//   if (chore_fg_skip(CH_NET)) return 0;
enum { CH_AUDIO = 1, CH_NET = 2, CH_WIFI = 4, CH_STORAGE = 8, CH_BOOT = 16, CH_WDOG = 32, CH_BT = 64 };
extern volatile uint32_t chore_moved;
uint32_t chore_core_id(void);
static inline int chore_fg_skip(uint32_t ch) { return (chore_moved & ch) && chore_core_id() != 0; }

#define CHORE_MAX_STEPS 12
typedef void (*chore_fn)(void);
// Before the loop starts (core 0): steps run in the order added.
int  chore_add(const char *name, chore_fn fn);

// One pass: os_calls, then every step, timed. Returns the busy microseconds.
uint32_t chore_pass(void);
// Core 0 for good: passes, WFE between them (the event stream, ~150 us, and
// core 1's SEVs wake it). Never returns.
void chore_loop(void) __attribute__((noreturn));

// The watchdog gate: core 0 feeds the hardware watchdog only while core 1's
// heartbeat moved in the last CHORE_FG_DEAD_MS (above every watcher limit,
// the 30 s loading hint included), so a core 1 wedged with IRQs masked still
// reboots the console. 1 = feed.
#define CHORE_FG_DEAD_MS 30000
int  chore_fg_alive(uint64_t now_ms, uint64_t beat);
void chore_fg_beat(void);                   // core 1: at pause points and in the foreground's idle loop
uint64_t chore_fg_beat_ms(void);            // core 0: the last beat (ms), for chore_fg_alive

// "{"busy_pct":N,"passes":N,"steps":[{"name":..,"max_us":..,"avg_us":..},..],"locks":{..},"calls":{..}}"
int  chore_json(char *out, int n);
// Core 0's busy share over the last full second, -1 before the loop runs.
int  chore_busy_percent(void);

#endif
