// test_rng.c - host test of src/kernel/rng.c (agent C): the generator warms
// up after enable without anyone waiting for it; sys_random's reads never
// spin through the warm-up; the pool serves the first reads at once.
// Simulated RNG200: output starts WARM ms after enable, then RATE words/ms
// into a 32-word FIFO. Every register read advances the clock 1 us.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rng_sim.h"
#include "../../src/kernel/rng.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (c) printf("  ok   "); else { printf("  FAIL "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

static uint64_t now_us, en_at, filled_at;
static int enabled, fifo, master_fail, warm_ms = 300, rate = 8, dead, enables;
static uint32_t ctr = 0x12345678;

static void sim_fill(void)
{
    if (!enabled || dead || now_us < en_at + (uint64_t)warm_ms * 1000) { filled_at = now_us; return; }
    uint64_t from = filled_at > en_at + (uint64_t)warm_ms * 1000 ? filled_at : en_at + (uint64_t)warm_ms * 1000;
    uint64_t add = (now_us - from) * (uint64_t)rate / 1000;
    if (add) { fifo = fifo + (int)add > 32 ? 32 : fifo + (int)add; filled_at = now_us; }
}
unsigned int mmio_read(long reg)
{
    now_us += 1;
    sim_fill();
    switch (reg - (PERIPHERAL_BASE + 0x104000)) {
    case 0x0C: return enabled && !dead && now_us >= en_at + (uint64_t)warm_ms * 1000 ? 0x50000 : (enabled ? 8 : 0);
    case 0x18: return master_fail ? 0x80000000u : 0;
    case 0x20: if (fifo > 0) { fifo--; ctr = ctr * 1103515245u + 12345u; return ctr; } return 0;
    case 0x24: return (unsigned)fifo | (2u << 8);
    default: return 0;
    }
}
void mmio_write(long reg, unsigned int val)
{
    switch (reg - (PERIPHERAL_BASE + 0x104000)) {
    case 0x00: if (val & 1) { enabled = 1; en_at = now_us; filled_at = now_us; fifo = 0; enables++; } else enabled = 0; break;
    case 0x18: if (val & 0x80000000u) master_fail = 0; break;
    }
}
uint64_t deadline_ms(uint32_t ms) { return now_us + (uint64_t)ms * 1000; }
int expired(uint64_t d) { return now_us >= d; }
void dbg_log(const char *s) { printf("    [log] %s\n", s); }

static uint64_t timed_read(void *b, size_t n, int *r)
{
    uint64_t t0 = now_us;
    *r = rng_read(b, n);
    return now_us - t0;
}
static void frames(int ms) { for (uint64_t end = now_us + (uint64_t)ms * 1000; now_us < end; ) { now_us += 16667 / 4; rng_frame(); } }

int main(void)
{
    uint8_t b[600];
    int r;
    printf("boot: enable, nobody waits\n");
    uint64_t t0 = now_us;
    rng_begin();
    CHECK(now_us - t0 < 50, "rng_begin returns at once (%llu us)", (unsigned long long)(now_us - t0));
    uint64_t d = timed_read(b, 48, &r);
    CHECK(r == RNG_NOT_READY && d < 100, "read during warm-up: RNG_NOT_READY in %llu us (was a 100 ms spin)", (unsigned long long)d);
    rng_frame();
    CHECK(!rng_ready() && rng_pool_bytes() == 0, "frame during warm-up: nothing yet");
    frames(400);
    CHECK(rng_ready(), "warm after ~%d ms of frames", warm_ms);
    CHECK(rng_pool_bytes() == 512, "pool full (%u bytes)", rng_pool_bytes());
    printf("first program read: from the pool\n");
    memset(b, 0, sizeof b);
    d = timed_read(b, 48, &r);
    CHECK(r == 0 && d < 20, "48 bytes in %llu us", (unsigned long long)d);
    int nz = 0; for (int i = 0; i < 48; i++) nz += b[i] != 0;
    CHECK(nz > 40, "bytes filled (%d of 48 non-zero)", nz);
    CHECK(rng_pool_bytes() == 512 - 48, "pool down to %u", rng_pool_bytes());
    printf("bigger than the pool: rest from the FIFO, bounded\n");
    d = timed_read(b, 600, &r);
    CHECK(r == 0, "600 bytes ok in %llu us", (unsigned long long)d);
    CHECK(rng_pool_bytes() == 0, "pool used up");
    printf("a lockout: restart, not ready meanwhile, then fine\n");
    master_fail = 1;
    d = timed_read(b, 16, &r);
    CHECK(r == RNG_NOT_READY && d < 100, "lockout -> restarted, RNG_NOT_READY in %llu us", (unsigned long long)d);
    CHECK(enables == 2, "re-enabled once (%d)", enables);
    frames(400);
    d = timed_read(b, 16, &r);
    CHECK(r == 0, "after the restart warm-up: ok (%llu us)", (unsigned long long)d);
    printf("a dead generator: fails after the warm-up limit, never weaker data\n");
    dead = 1; master_fail = 1;
    frames(10);
    frames(2500);
    memset(b, 0, sizeof b);
    d = timed_read(b, 600, &r);
    CHECK(r == RNG_FAILED || r == RNG_NOT_READY, "dead -> error %d in %llu us", r, (unsigned long long)d);
    frames(2500);
    r = rng_read(b, 600);
    CHECK(r == RNG_FAILED, "and finally RNG_FAILED (%d)", r);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
