// rng.c - BCM2711 RNG200 (the Pi 4's hardware random number generator).
// See rng.h. Register layout as documented for the iProc RNG200 block
// (BCM2711 peripheral 0x7E104000; ARM 0xFE104000 in low-peripheral mode):
//   0x00 CTRL           bits 0..12 RBG enable (1 = on), 13.. clock divider
//   0x04 RNG_SOFT_RESET bit 0
//   0x08 RBG_SOFT_RESET bit 0
//   0x0C TOTAL_BIT_COUNT        bits produced since enable
//   0x10 TOTAL_BIT_COUNT_THRESHOLD   warm-up before output is valid
//   0x18 INT_STATUS     bit 31 master fail lockout (needs a reset)
//   0x20 FIFO_DATA      one 32-bit word per read
//   0x24 FIFO_COUNT     bits 0..7 words available, 8..15 threshold
//
// Warm-up (agent C): the generator needs a few hundred ms after enable
// before its FIFO delivers. rng_begin() enables it at boot without waiting;
// rng_frame() (every frame, from the main loop and the in-app pump) only
// reads what the FIFO already holds into a small pool. So the first
// sys_random of a program is served from the pool at once, and rng_read()
// never spins through the warm-up: while it lasts, it returns RNG_NOT_READY
// (sys_random: PIN_E_AGAIN) instead of blocking the frame. Once warm, a
// read past the pool waits for the FIFO (bounded, a few us per word).
// Host test: test/rng_host (-DRNG_HOST: simulated registers and clock).
// Polled; every wait is bounded. GPL-2.0-or-later (this project).
#include <string.h>
#include "rng.h"
#ifndef RNG_HOST
#include "io.h"
#include "kernel.h"
#include "dbg.h"
#else
#include "../../test/rng_host/rng_sim.h"
#endif

#define RNG_BASE       (PERIPHERAL_BASE + 0x104000)
#define RNG_CTRL       (RNG_BASE + 0x00)
#define RNG_SOFT_RST   (RNG_BASE + 0x04)
#define RBG_SOFT_RST   (RNG_BASE + 0x08)
#define RNG_TOTAL      (RNG_BASE + 0x0C)
#define RNG_THRESH     (RNG_BASE + 0x10)
#define RNG_INT_STATUS (RNG_BASE + 0x18)
#define RNG_FIFO_DATA  (RNG_BASE + 0x20)
#define RNG_FIFO_COUNT (RNG_BASE + 0x24)

#define RBGEN_MASK     0x1FFFu
#define MASTER_FAIL    0x80000000u

#define WARMUP_MS      2000            // no output this long after enable: the generator is broken
#define POOL_BYTES     512             // a few TLS handshakes' worth of seed material
#define FRAME_WORDS    32              // most FIFO words rng_frame() takes per call

enum { R_OFF, R_WARMING, R_ON, R_FAILED };
static int state;
static uint64_t warm_deadline;
static uint8_t pool[POOL_BYTES];
static unsigned pool_n;
static unsigned restarts;

// Reset + enable; returns at once (no warm-up wait).
static void rng_enable(void)
{
    mmio_write(RNG_CTRL, mmio_read(RNG_CTRL) & ~RBGEN_MASK);
    mmio_write(RNG_SOFT_RST, 1); mmio_write(RNG_SOFT_RST, 0);
    mmio_write(RBG_SOFT_RST, 1); mmio_write(RBG_SOFT_RST, 0);
    mmio_write(RNG_INT_STATUS, 0xFFFFFFFFu);                    // clear (write 1 to clear)
    mmio_write(RNG_THRESH, 0x40000);
    mmio_write(RNG_FIFO_COUNT, 2u << 8);
    mmio_write(RNG_CTRL, (3u << 13) | 1u);                      // divider 3, RBG on
    warm_deadline = deadline_ms(WARMUP_MS);
    state = R_WARMING;
}

void rng_begin(void)
{
    if (state == R_OFF) rng_enable();
}

// Bring the state up to date without waiting. 1 = delivering.
static int rng_check(void)
{
    if (state == R_OFF) rng_enable();
    if (state == R_FAILED) return 0;
    if (mmio_read(RNG_INT_STATUS) & MASTER_FAIL) {              // self-test lockout: restart
        if (restarts++ >= 3) { dbg_log("rng: master fail lockout again: giving up"); state = R_FAILED; return 0; }
        dbg_log("rng: master fail lockout: restarting");
        rng_enable();
        return 0;
    }
    if (state == R_WARMING) {
        if (mmio_read(RNG_TOTAL) > 16 && (mmio_read(RNG_FIFO_COUNT) & 0xFF)) { state = R_ON; restarts = 0; }
        else if (expired(warm_deadline)) { dbg_log("rng: no output after enable"); state = R_FAILED; return 0; }
        else return 0;
    }
    return 1;
}

// Up to max words the FIFO already holds -> o. Returns bytes written.
static size_t fifo_take(uint8_t *o, size_t n, unsigned max)
{
    size_t got = 0;
    uint32_t avail = mmio_read(RNG_FIFO_COUNT) & 0xFF;
    while (avail-- && max-- && got < n) {
        uint32_t w = mmio_read(RNG_FIFO_DATA);
        size_t k = n - got < 4 ? n - got : 4;
        memcpy(o + got, &w, k);
        got += k;
    }
    return got;
}

void rng_frame(void)
{
    if (state == R_FAILED || !rng_check() || pool_n == POOL_BYTES) return;
    pool_n += (unsigned)fifo_take(pool + pool_n, POOL_BYTES - pool_n, FRAME_WORDS);
}

int rng_read(void *buf, size_t n)
{
    uint8_t *o = buf;
    // more than the pool holds needs the FIFO: not while it warms up (the
    // pool is left alone then, for the retry)
    if (n > pool_n && !rng_check()) return state == R_FAILED ? RNG_FAILED : RNG_NOT_READY;
    // from the pool first (taken from the end; what's handed out is wiped)
    size_t k = n < pool_n ? n : pool_n;
    if (k) {
        memcpy(o, pool + pool_n - k, k);
        memset(pool + pool_n - k, 0, k);
        pool_n -= (unsigned)k;
        o += k; n -= k;
    }
    if (!n) return 0;
    uint64_t d = deadline_ms(100 + (uint32_t)(n / 64));         // ~kbit/ms: generous bound
    while (n) {
        if (mmio_read(RNG_INT_STATUS) & MASTER_FAIL) {
            if (!rng_check()) return state == R_FAILED ? RNG_FAILED : RNG_NOT_READY;
            continue;
        }
        size_t g = fifo_take(o, n, 256);
        o += g; n -= g;
        if (n && !g && expired(d)) { dbg_log("rng: timeout"); return RNG_FAILED; }
    }
    return 0;
}

int rng_ready(void) { return state == R_ON; }
unsigned rng_pool_bytes(void) { return pool_n; }
