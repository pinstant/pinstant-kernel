// rng.h - the BCM2711 hardware random number generator (RNG200) for
// sys_random (pin_abi rc7). GPL-2.0-or-later (this project).
#ifndef RNG_H
#define RNG_H

#include <stdint.h>
#include <stddef.h>

#define RNG_NOT_READY (-2)   // still warming up after boot: try again shortly
#define RNG_FAILED    (-1)   // the generator does not deliver (never falls back to anything weaker)

// At boot: enable the generator; returns at once (it warms up by itself).
void rng_begin(void);
// Every frame (main loop and in-app pump): moves what the FIFO already
// holds into a small pool, a few words at most; never waits.
void rng_frame(void);
// Fill buf with n random bytes from the hardware generator: from the pool,
// then the FIFO. 0 ok, RNG_NOT_READY during the warm-up (never blocks on
// it), RNG_FAILED if the generator failed or did not deliver in time.
int rng_read(void *buf, size_t n);
int rng_ready(void);           // warmed up and delivering
unsigned rng_pool_bytes(void); // bytes waiting in the pool

#endif
