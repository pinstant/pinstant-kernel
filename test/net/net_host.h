// net_host.h - shims so src/net builds on a Linux host (test/net harness).
#ifndef NET_HOST_H
#define NET_HOST_H
#include <stdint.h>
#include <stdio.h>
#include <time.h>
static inline uint64_t read_cntpct(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint32_t read_cntfrq(void) { return 1000000000u; }
static inline uint64_t deadline_ms(uint32_t ms) { return read_cntpct() + (uint64_t)ms * 1000000ull; }
static inline int expired(uint64_t d) { return read_cntpct() >= d; }
static inline void dbg_log(const char *s) { printf("[dbg] %s\n", s); }
static inline void dbg_log2(const char *a, const char *b) { printf("[dbg] %s%s\n", a, b); }
static inline void dbg_logdec(const char *a, long v) { printf("[dbg] %s%ld\n", a, v); }
static inline void dbg_loghex(const char *a, unsigned long v) { printf("[dbg] %s0x%lx\n", a, v); }
#endif
