// chore.c - core 0's chore loop for SMP stage 2 (chore.h, docs/smp.md). GPL-2.0-or-later.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "chore.h"
#include "smpcall.h"
#include "spin.h"

volatile uint32_t chore_moved;
uint32_t chore_core_id(void) { return smp_core_id(); }

static struct chore_status st __attribute__((aligned(64)));
static uint32_t st_b;

static struct {
    const char *name;
    chore_fn fn;
    uint32_t max_us, last_us;
    uint64_t sum_us, runs;
} step[CHORE_MAX_STEPS];
static int nsteps;
static uint32_t npasses;

static volatile uint64_t fg_beat_ms __attribute__((aligned(64)));
static uint32_t busy_pct;                    // the last full second
static uint64_t win_t0, win_busy;

#ifdef HOST
#include <time.h>
static inline uint64_t now_us(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000;
}
#else
#include "kernel.h"
static inline uint64_t now_us(void) { return read_cntpct() * 1000000 / read_cntfrq(); }
// sevl + wfe first: clears this core's event register, which its own SEVs
// (every spin_unlock) leave set, so the second wfe really sleeps until the
// next event-stream tick, an IRQ or another core's SEV. With a plain wfe the
// loop spun (Pi, step 3: 31M passes a minute, 75 % busy, cores 2-3 woken too).
static inline void cpu_wait(void) { __asm__ volatile("sevl; wfe; wfe" ::: "memory"); }
// The generic timer's event stream on this core: an event each time bit
// EVNTI of the count flips, 2^(EVNTI+1) ticks apart: 8192 ticks = 152 us at
// 54 MHz. It bounds every WFE here (and in spin.c), so a lost SEV costs
// at most that. CNTHCTL_EL2: EVNTEN bit 2, EVNTDIR bit 3, EVNTI bits 7:4.
static void event_stream_on(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cnthctl_el2" : "=r"(v));
    v = (v & ~0xF8ull) | (12ull << 4) | (1ull << 2);
    __asm__ volatile("msr cnthctl_el2, %0; isb" :: "r"(v) : "memory");
}
#endif

void chore_status_begin(void) { st_b = smp_seq_write_begin(&st.seq); }
struct chore_status *chore_status_w(void) { return &st; }
void chore_status_end(void) { st.passes = npasses; smp_seq_write_end(&st.seq, st_b); }

void chore_status_read(struct chore_status *out)
{
    uint32_t s0;
    do {
        s0 = smp_seq_read_begin(&st.seq);
        const volatile struct chore_status *v = &st;
        out->net_changes = v->net_changes;
        out->net_flags = v->net_flags;
        out->job_done = v->job_done;
        out->job_rc = v->job_rc;
        out->storage_gen = v->storage_gen;
        out->storage_state = v->storage_state;
        out->storage_mounted = v->storage_mounted;
        out->storage_progress = v->storage_progress;
        out->wifi_state = v->wifi_state;
        out->passes = v->passes;
    } while (smp_seq_read_retry(&st.seq, s0));
    out->seq = s0;
}

int chore_busy_percent(void) { return win_t0 ? (int)__atomic_load_n(&busy_pct, __ATOMIC_RELAXED) : -1; }

int chore_add(const char *name, chore_fn fn)
{
    if (nsteps >= CHORE_MAX_STEPS || !fn) return -1;
    step[nsteps].name = name;
    step[nsteps].fn = fn;
    return nsteps++;
}

uint32_t chore_pass(void)
{
    assert_core(0, "chore_pass");
    uint64_t t0 = now_us(), t = t0;
    smp_drain(&os_calls, SMP_RING_SLOTS);
    for (int i = 0; i < nsteps; i++) {
        step[i].fn();
        uint64_t n = now_us();
        uint32_t us = (uint32_t)(n - t);
        step[i].last_us = us;
        if (us > step[i].max_us) step[i].max_us = us;
        step[i].sum_us += us;
        step[i].runs++;
        t = n;
    }
    npasses++;
    uint32_t busy = (uint32_t)(t - t0);
    if (!win_t0) win_t0 = t0;
    win_busy += busy;
    if (t - win_t0 >= 1000000) {
        busy_pct = (uint32_t)(win_busy * 100 / (t - win_t0));
        win_t0 = t;
        win_busy = 0;
    }
    return busy;
}

#ifndef HOST
void chore_loop(void)
{
    event_stream_on();
    for (;;) {
        chore_pass();
        if (!smp_ring_pending(&os_calls)) cpu_wait();   // the next event-stream tick or a SEV
    }
}
#endif

int chore_fg_alive(uint64_t now_ms, uint64_t beat)
{
    return beat && now_ms - beat < CHORE_FG_DEAD_MS;
}

void chore_fg_beat(void)
{
    __atomic_store_n(&fg_beat_ms, now_us() / 1000, __ATOMIC_RELAXED);
}

uint64_t chore_fg_beat_ms(void) { return __atomic_load_n(&fg_beat_ms, __ATOMIC_RELAXED); }

int chore_json(char *out, int n)
{
    int k = snprintf(out, n, "{\"busy_pct\":%u,\"passes\":%u,\"steps\":[", busy_pct, npasses);
    for (int i = 0; i < nsteps && k < n; i++)
        k += snprintf(out + k, n - k, "%s{\"name\":\"%s\",\"max_us\":%u,\"avg_us\":%u}", i ? "," : "",
                      step[i].name, step[i].max_us, step[i].runs ? (uint32_t)(step[i].sum_us / step[i].runs) : 0);
    if (k < n) k += snprintf(out + k, n - k, "],\"locks\":");
    if (k < n) k += spin_json(out + k, n - k);
    if (k < n) k += snprintf(out + k, n - k, ",\"calls\":{\"fg_posted\":%u,\"fg_full\":%u,\"os_posted\":%u,\"os_full\":%u}}",
                             fg_calls.posted, fg_calls.full, os_calls.posted, os_calls.full);
    return k < n ? k : n - 1;
}
