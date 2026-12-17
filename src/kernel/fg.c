// fg.c - the foreground lock (fg.h). GPL-2.0-or-later. Agent D.
#include <stdio.h>
#include "fg.h"
#include "spin.h"

static volatile uint32_t live;
static uint32_t depth[SPIN_CORES];          // each core reads and writes only its own
struct fg_stats fg_stats;
#if defined(__aarch64__) && !defined(HOST)
static inline uint64_t fg_ticks(void) { uint64_t t; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t)); return t; }
static inline uint64_t fg_freq(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f; }
#else
static inline uint64_t fg_ticks(void) { return 0; }
static inline uint64_t fg_freq(void) { return 1; }
#endif

void fg_go_live(void) { live = 1; }
void fg_go_off(void) { live = 0; }   // duo.c: once no core holds it (both copies ended)
uint64_t fg_wait_ticks[SPIN_CORES];   // time each core spent waiting for another core's hold (duo go/no-go)
int  fg_live(void) { return (int)live; }

unsigned fg_depth(void) { return live ? depth[smp_core_id()] : 0; }

void fg_enter(void)
{
    if (!live) return;
    uint32_t c = smp_core_id();
    if (depth[c]) { depth[c]++; fg_stats.nested++; return; }
    if (!spin_trylock(L_FG)) {
        uint64_t t0 = fg_ticks();
        spin_lock(L_FG);
        fg_wait_ticks[c] += fg_ticks() - t0;
        fg_stats.contended++;
    }
    depth[c] = 1;
    fg_stats.enters++;
}

int fg_try_enter(void)
{
    if (!live) return 1;
    uint32_t c = smp_core_id();
    if (depth[c]) { depth[c]++; fg_stats.nested++; return 1; }
    if (!spin_trylock(L_FG)) { __atomic_add_fetch(&fg_stats.try_fail, 1, __ATOMIC_RELAXED); return 0; }
    depth[c] = 1;
    fg_stats.enters++;
    return 1;
}

void fg_leave(void)
{
    if (!live) return;
    uint32_t c = smp_core_id();
    if (!depth[c]) { __atomic_add_fetch(&fg_stats.violations, 1, __ATOMIC_RELAXED); return; }
    if (--depth[c]) return;
    spin_unlock(L_FG);
}

unsigned fg_wait_begin(void)
{
    if (!live) return 0;
    uint32_t c = smp_core_id();
    unsigned d = depth[c];
    if (!d) return 0;
    fg_stats.waits++;
    depth[c] = 0;
    spin_unlock(L_FG);
    return d;
}

void fg_wait_end(unsigned d)
{
    if (!live) return;
    uint32_t c = smp_core_id();
    if (depth[c]) {                          // this core took it again meanwhile and did not give it back
        __atomic_add_fetch(&fg_stats.violations, 1, __ATOMIC_RELAXED);
        return;
    }
    if (!d) return;
    if (!spin_trylock(L_FG)) {
        uint64_t t0 = fg_ticks();
        spin_lock(L_FG);
        fg_wait_ticks[c] += fg_ticks() - t0;
        fg_stats.contended++;
    }
    depth[c] = d;
}

int fg_json(char *out, int n)
{
    uint64_t f = fg_freq();
    return snprintf(out, (size_t)n, "{\"live\":%s,\"enters\":%llu,\"nested\":%llu,\"waits\":%llu,\"try_fail\":%llu,\"violations\":%u,"
        "\"contended\":%llu,\"wait_ms\":[%llu,%llu,%llu,%llu]}",
        live ? "true" : "false", (unsigned long long)fg_stats.enters, (unsigned long long)fg_stats.nested,
        (unsigned long long)fg_stats.waits, (unsigned long long)fg_stats.try_fail, fg_stats.violations,
        (unsigned long long)fg_stats.contended,
        (unsigned long long)(fg_wait_ticks[0] * 1000 / f), (unsigned long long)(fg_wait_ticks[1] * 1000 / f),
        (unsigned long long)(fg_wait_ticks[2] * 1000 / f), (unsigned long long)(fg_wait_ticks[3] * 1000 / f));
}
