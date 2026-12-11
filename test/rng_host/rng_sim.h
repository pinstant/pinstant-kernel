// rng_sim.h - simulated RNG200 registers and clock for test/rng_host.
#ifndef RNG_SIM_H
#define RNG_SIM_H
#include <stdint.h>
#define PERIPHERAL_BASE 0xFE000000L
unsigned int mmio_read(long reg);
void mmio_write(long reg, unsigned int val);
uint64_t deadline_ms(uint32_t ms);
int expired(uint64_t deadline);
void dbg_log(const char *s);
#endif
