#ifndef KERNEL_H
#define KERNEL_H

#include <stdint.h>

// Compiled with kernel.c on every build, including incremental builds.
extern const char pi_kernel_build[];

// Generic timer (ARMv8). The firmware leaves the counter running.
static inline uint64_t read_cntpct(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
    return v;
}
static inline uint32_t read_cntfrq(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v ? (uint32_t)v : 54000000u;   // BCM2711 crystal if unset
}

// Timeouts for busy-waits: d = deadline_ms(50); while (!cond) if (expired(d)) ...
static inline uint64_t deadline_ms(uint32_t ms) {
    return read_cntpct() + (uint64_t)read_cntfrq() * ms / 1000;
}
static inline int expired(uint64_t deadline) { return read_cntpct() >= deadline; }

// Dev aid: while there's no working reboot input, reboot every N seconds via
// the watchdog so the Pi re-fetches kernel8.img over TFTP (push a new kernel,
// wait <= N s, it's running). 0 = off.
#ifndef DEV_AUTOREBOOT_S
#define DEV_AUTOREBOOT_S 0
#endif

void pi_reboot(void);
void pi_stop_prepare(void);                 // what a stop does before the power may go (pi_reboot does it too)
void pi_poweroff_attempt(void);             // unproven on the Pi 400: see kernel.c; not called by default
void pi_watchdog_arm(unsigned int ticks);   // ticks of 1/65536 s, max ~16 s   // full SoC reset via the BCM2711 PM watchdog
void pi_watchdog_emergency(void) __attribute__((noreturn)); // terminal, no callbacks/locks
void main(void);

#endif
