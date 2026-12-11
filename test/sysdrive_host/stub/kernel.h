// Host stub of src/kernel/kernel.h for the sysdrive write-queue test.
#ifndef KERNEL_H
#define KERNEL_H
#include <stdint.h>
extern uint64_t host_ticks;            // 1 tick = 1 us; the test advances it
static inline uint64_t read_cntpct(void) { return ++host_ticks; }
static inline uint32_t read_cntfrq(void) { return 1000000; }
static inline uint64_t deadline_ms(uint32_t ms) { return host_ticks + (uint64_t)ms * 1000; }
static inline int expired(uint64_t d) { return host_ticks >= d; }
#endif
