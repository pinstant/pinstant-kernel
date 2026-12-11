// gic.h - the BCM2711 GIC-400 (GICv2): distributor at 0xFF841000, CPU
// interface at 0xFF842000 (low-peripheral mode). docs/smp-design.md.
//
// IDs: SGI 0..15 (software, between cores), PPI 16..31 (per core: 26 =
// CNTHP, the EL2 hypervisor timer; 30 = CNTP, the EL1 physical timer), SPI
// 32.. (peripherals; routed to core 0). Everything is group 0 and nothing
// is enabled until someone asks; the kernel takes IRQs only where it
// unmasks them (background slices, the app watcher). GPL-2.0-or-later.
#ifndef GIC_H
#define GIC_H
#include <stdint.h>

#define GIC_PPI_CNTHP 26
#define GIC_PPI_CNTP  30
#define GIC_SPURIOUS  1023

// Distributor, once (core 0): SPIs routed to core 0, priority 0xA0, all
// disabled; then the distributor on. Idempotent.
void     gic_init(void);
// This core's CPU interface (every core, also core 0): priority mask
// 0xF0, binary point 0, on. Calls gic_init() first on core 0 if needed.
void     gic_init_cpu(void);
// Priority: lower is more urgent; the kernel uses 0x80..0xE0.
void     gic_enable(uint32_t id, uint8_t prio);     // SGI/PPI: this core's bank
void     gic_disable(uint32_t id);
void     gic_set_target(uint32_t spi, uint8_t cores); // SPI to a core mask (bit n = core n)
// In an IRQ handler: the IAR value (id = iar & 0x3FF, GIC_SPURIOUS = none),
// and the end of the interrupt with that same value.
uint32_t gic_ack(void);
void     gic_eoi(uint32_t iar);
// Software interrupt n (0..15) to one core.
void     gic_send_sgi(int core, uint32_t n);
// One line for the logs: "gic: GIC-400 rev r, 192 IDs, ..."; 0 = not a GIC-400.
int      gic_describe(char *out, int n);

#endif
