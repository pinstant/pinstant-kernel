#ifndef IO_H
#define IO_H

// Pi 4 (BCM2711) peripheral base as the ARM sees it in the firmware's default
// "low peripheral" mode: 0xFE000000 (0x47E000000 only with arm_peri_high=1;
// 0x3F000000 on the Pi 3). The old value 0xFE00000000 (one zero too many)
// faulted on the very first MMIO access. UL keeps the #define math 64-bit.
#ifndef PERIPHERAL_BASE
#define PERIPHERAL_BASE 0xFE000000UL
#endif

void       mmio_write(long reg, unsigned int val);
unsigned int mmio_read(long reg);

#endif
