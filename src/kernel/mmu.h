#ifndef MMU_H
#define MMU_H

// Identity-map memory (RAM cached, DMA/VideoCore memory non-cacheable,
// peripherals device) and turn on the MMU, D-cache and I-cache at EL2.
void mmu_init(void);

// Game slot (0x80000000 .. 0xC0000000) touch tracking, per 2 MB block
// (block i = 0x80000000 + i * 2 MB): reset at program start, read at
// suspend, marked for blocks restored from a snapshot.
void mmu_track_reset(void);
int  mmu_track_touched(int i);
void mmu_track_mark(int i);

// SMP (docs/smp-design.md stage 1): a secondary core, MMU off, calls this
// first (smp.c's entry): CPUECTLR.SMPEN checked (set if the firmware left
// it clear), its own L1 D-cache invalidated (never the shared L2), then
// core 0's MAIR/TCR/TTBR0 and SCTLR_EL2 on this core. TLB maintenance is
// broadcast (tlbi alle2is), so one core's change reaches all.
// Rules once cores 1-3 run: set/way cache operations clean only the calling
// core's L1, so DMA and GPU buffers use clean / invalidate by VA (dc cvac /
// civac); normal memory is inner shareable already.
void mmu_enable_secondary(void);
// SMPEN as each core found it: 0 not up yet, 1 set by the firmware, 2 was
// clear and set here (the armstub should have: worth a log line on core 0).
int  mmu_core_smpen(int core);
// The ARM-side RAM end below 1 GB as the firmware reported it at mmu_init
// (gpu_mem decides it): the background program pool stops here (bgsched.c).
extern unsigned long mmu_arm_ram_end;
// Fatal-exception stack top per core (0 = keep the core's sp); see mmu.c.
extern unsigned long exc_sp[4];

#endif
