// mmu.c - identity-mapped MMU + caches at EL2 (BCM2711, low-peripheral mode).
//
// With the MMU off every access is Device-nGnRnE (no caching, no merging),
// which made full-screen drawing take seconds per frame. Memory map:
//
//   0 .. ARM RAM end            Normal write-back (cached)
//     except the .dma block     Normal non-cacheable (mailbox + xHCI DMA)
//     and the .gpumem block     Normal non-cacheable (V3D page table + BOs)
//     and 0x1C000000 + 256 MB   Normal non-cacheable (second BO arena, v3d_pool.h)
//   ARM RAM end .. 1 GB         Normal non-cacheable (VideoCore memory:
//                               framebuffer - CPU writes go straight out)
//   1 GB .. 0xFC000000          Normal write-back (rest of the 4 GB RAM)
//   0xFC000000 .. 4 GB          Device-nGnRE (peripherals, PCIe regs)
//   0x6_0000_0000 + 1 GB        Device-nGnRE (PCIe outbound: VL805 xHCI)
//
// 4 KB granule, 39-bit VA (T0SZ=25): one L1 table (1 GB entries) plus L2
// tables (2 MB blocks) for the first and the fourth gigabyte.

#include "mmu.h"
#include "mb.h"
#include "v3d_pool.h"

typedef unsigned long u64;

#define ATTR_DEVICE 0   // MAIR attr0 = 0x04 Device-nGnRE
#define ATTR_WB     1   // MAIR attr1 = 0xFF Normal WB RA/WA
#define ATTR_NC     2   // MAIR attr2 = 0x44 Normal non-cacheable

#define BLK(attr)   (1UL | ((u64)(attr) << 2) | (1UL << 10) /*AF*/ | \
                     ((attr) == ATTR_DEVICE ? (1UL << 54) /*XN*/ : (3UL << 8) /*ISH*/))

static u64 __attribute__((aligned(4096))) l1[512];
static u64 __attribute__((aligned(4096))) l2_0[512];   // 0 .. 1 GB
static u64 __attribute__((aligned(4096))) l2_3[512];   // 3 .. 4 GB
// 2 .. 3 GB = the game slot (loader.c), in 2 MB blocks so the access flag
// tells which blocks a program touched (suspend to disk writes only those;
// docs/suspend-design.md 3.3). Blocks start with AF = 0 after
// mmu_track_reset(); the first access faults once and the handler below
// sets AF and returns. At most 512 faults per program run.
u64 __attribute__((aligned(4096))) mmu_l2_game[512];

#define GAME_GB 0x80000000UL
#define AF_BIT  (1UL << 10)

void mmu_track_reset(void)
{
    for (int i = 0; i < 512; i++) mmu_l2_game[i] &= ~AF_BIT;
    __asm__ volatile("dsb ishst; tlbi alle2is; dsb ish; isb" ::: "memory");   // all cores (SMP)
}
int mmu_track_touched(int i) { return i >= 0 && i < 512 && (mmu_l2_game[i] & AF_BIT) != 0; }
void mmu_track_mark(int i)
{
    if (i < 0 || i >= 512) return;
    mmu_l2_game[i] |= AF_BIT;
    __asm__ volatile("dsb ish; isb" ::: "memory");
}

// Synchronous exceptions at EL2 (vector slots 0 and 4, boot.S) come here
// first. An access-flag fault in the game slot is fixed up and returns;
// anything else goes on to the fatal handler like the other slots. Only
// x0..x3 are used, saved on the current stack.
__asm__(
    ".text\n"
    ".macro af_entry n\n"
    ".global af_entry\\n\n"
    "af_entry\\n:\n"
    "    stp  x0, x1, [sp, #-32]!\n"
    "    stp  x2, x3, [sp, #16]\n"
    "    mrs  x0, esr_el2\n"
    "    lsr  x1, x0, #26\n"
    "    cmp  x1, #0x25\n"                   // data abort, same EL
    "    b.eq 1f\n"
    "    cmp  x1, #0x21\n"                   // instruction abort, same EL
    "    b.ne 9f\n"
    "1:  and  x1, x0, #0x3c\n"
    "    cmp  x1, #0x08\n"                   // FSC 0b0010xx: access flag fault
    "    b.ne 9f\n"
    "    mrs  x0, far_el2\n"
    "    mov  x1, #0x80000000\n"
    "    sub  x0, x0, x1\n"
    "    lsr  x1, x0, #30\n"
    "    cbnz x1, 9f\n"                      // not in the game GB
    "    lsr  x0, x0, #21\n"
    "    adrp x1, mmu_l2_game\n"
    "    add  x1, x1, :lo12:mmu_l2_game\n"
    "    add  x1, x1, x0, lsl #3\n"
    "    ldr  x2, [x1]\n"
    "    orr  x2, x2, #(1 << 10)\n"
    "    str  x2, [x1]\n"
    "    dsb  ish\n"
    "    isb\n"
    "    ldp  x2, x3, [sp, #16]\n"
    "    ldp  x0, x1, [sp], #32\n"
    "    eret\n"
    "9:  ldp  x2, x3, [sp, #16]\n"
    "    ldp  x0, x1, [sp], #32\n"
    "    mov  x6, x30\n"                    // the caller (a bad blr: its call site) and the
    "    mov  x7, sp\n"                     // faulting sp, for the panic log
    "    mov  x0, #\\n\n"
    "    mrs  x1, esr_el2\n"
    "    mrs  x2, elr_el2\n"
    "    mrs  x3, far_el2\n"
    "    mrs  x4, mpidr_el1\n"              // the fault stack of this core (exc_sp[]);
    "    and  x4, x4, #3\n"                 // 0 = keep its own sp
    "    adrp x5, exc_sp\n"
    "    add  x5, x5, :lo12:exc_sp\n"
    "    ldr  x4, [x5, x4, lsl #3]\n"
    "    cbz  x4, 8f\n"
    "    mov  sp, x4\n"
    "8:  mov  x4, x6\n"
    "    mov  x5, x7\n"
    "    bl   exc_handler\n"
    "    b    .\n"
    ".ltorg\n"
    ".endm\n"
    "af_entry 0\n"
    "af_entry 4\n");

// What mmu_init set on core 0, for the secondaries (SMP stage 1); a line of its own.
static struct { u64 mair, tcr, ttbr0, sctlr, _pad[4]; } smp_regs __attribute__((aligned(64)));
static int smp_smpen[4];
static int smp_check_smpen(void);

extern char __dma_start[], __dma_end[];
extern char __stack_top[];
// Fatal-exception stack per core (boot.S vslot, af_entry above): the vectors
// set sp = exc_sp[core] before exc_handler; 0 keeps the core's own sp. Core 0
// starts on the boot stack; smp.c fills the secondaries and swaps 0 and 1 at
// the USE_SMP=2 hand-over (the main thread moves to core 1 on __stack_top).
unsigned long exc_sp[4] = { (unsigned long)__stack_top, 0, 0, 0 };
extern char __gpumem_start[], __gpumem_end[];

// ARM-side RAM size below 1 GB (the rest of the first GB belongs to the VC).
static u64 arm_mem_end(void)
{
    mbox[0] = 8 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = 0x00010005; mbox[3] = 8; mbox[4] = 0; mbox[5] = 0; mbox[6] = 0;
    mbox[7] = MBOX_TAG_LAST;
    if (mbox_call(MBOX_CH_PROP) && mbox[6]) return (u64)mbox[5] + mbox[6];
    return 0x3B400000UL;                       // typical 4 GB / gpu_mem=64
}

// Invalidate the data cache by set/way (contents left by firmware), levels
// 0 .. max_level - 1. Core 0 at boot: all levels. A secondary core: only
// its own L1 - the Cortex-A72 L2 is shared, and core 0's dirty lines are in it.
static void dcache_invalidate_levels(u64 max_level)
{
    u64 clidr;
    __asm__ volatile("mrs %0, clidr_el1" : "=r"(clidr));
    for (u64 level = 0; level < max_level; level++) {
        u64 ctype = (clidr >> (level * 3)) & 7;
        if (ctype < 2) continue;               // no data cache at this level
        u64 ccsidr;
        __asm__ volatile("msr csselr_el1, %0; isb" : : "r"(level << 1));
        __asm__ volatile("mrs %0, ccsidr_el1" : "=r"(ccsidr));
        u64 line = (ccsidr & 7) + 4;           // log2(line bytes)
        u64 ways = ((ccsidr >> 3) & 0x3ff);
        u64 sets = ((ccsidr >> 13) & 0x7fff);
        int wshift = ways ? __builtin_clz((unsigned)ways) : 0;   // way field at the top
        for (u64 w = 0; w <= ways; w++)
            for (u64 s = 0; s <= sets; s++) {
                u64 v = (w << wshift) | (s << line) | (level << 1);
                __asm__ volatile("dc isw, %0" : : "r"(v));
            }
    }
    __asm__ volatile("dsb sy; isb");
}

unsigned long mmu_arm_ram_end;
void mmu_init(void)
{
    mmu_arm_ram_end = arm_mem_end();
    u64 ram_end = mmu_arm_ram_end & ~0x1FFFFFUL;         // whole 2 MB blocks only
    u64 dma_lo = (u64)__dma_start, dma_hi = (u64)__dma_end;
    u64 gpu_lo = (u64)__gpumem_start, gpu_hi = (u64)__gpumem_end;

    for (int i = 0; i < 512; i++) {
        u64 a = (u64)i << 21;
        int attr = a < ram_end ? ATTR_WB : ATTR_NC;
        if (a >= dma_lo && a < dma_hi) attr = ATTR_NC;
        if (a >= gpu_lo && a < gpu_hi) attr = ATTR_NC;
        if (a >= V3D_POOL2_BASE && a - V3D_POOL2_BASE < V3D_POOL2_BYTES) attr = ATTR_NC;  // second BO arena (v3d_pool.h)
        l2_0[i] = a | BLK(attr);
    }
    for (int i = 0; i < 512; i++) {
        u64 a = 0xC0000000UL + ((u64)i << 21);
        l2_3[i] = a | BLK(a >= 0xFC000000UL ? ATTR_DEVICE : ATTR_WB);
    }
    for (int i = 0; i < 512; i++) l1[i] = 0;
    l1[0] = (u64)l2_0 | 3;
    l1[1] = 0x40000000UL | BLK(ATTR_WB);
    for (int i = 0; i < 512; i++) mmu_l2_game[i] = (GAME_GB + ((u64)i << 21)) | BLK(ATTR_WB);
    l1[2] = (u64)mmu_l2_game | 3;
    l1[3] = (u64)l2_3 | 3;
    l1[24] = 0x600000000UL | BLK(ATTR_DEVICE);           // PCIe outbound window

    u64 mair = 0x04UL | (0xFFUL << 8) | (0x44UL << 16);
    u64 tcr = 25UL                       // T0SZ: 39-bit VA
            | (1UL << 8) | (1UL << 10)   // IRGN0/ORGN0 = WB WA
            | (3UL << 12)                // SH0 inner shareable
            | (0UL << 14)                // TG0 4 KB
            | (2UL << 16)                // PS 40-bit PA
            | (1UL << 23) | (1UL << 31); // RES1
    __asm__ volatile("dsb sy");
    dcache_invalidate_levels(7);
    __asm__ volatile(
        "msr mair_el2, %0\n"
        "msr tcr_el2, %1\n"
        "msr ttbr0_el2, %2\n"
        "isb\n"
        "tlbi alle2\n"
        "dsb sy\n"
        "isb\n"
        "ic iallu\n"
        "dsb sy\n"
        "isb\n"
        : : "r"(mair), "r"(tcr), "r"((u64)l1) : "memory");
    u64 sctlr;
    __asm__ volatile("mrs %0, sctlr_el2" : "=r"(sctlr));
    sctlr |= (1UL << 0) | (1UL << 2) | (1UL << 12);      // M, C, I
    sctlr &= ~((1UL << 1) | (1UL << 19));                // no alignment check, no WXN
    __asm__ volatile("msr sctlr_el2, %0; isb" : : "r"(sctlr) : "memory");

    // for mmu_enable_secondary: the secondaries read these with the MMU and
    // caches off, so they go out to RAM (by VA: through the shared L2 to RAM)
    smp_regs.mair = mair;
    smp_regs.tcr = tcr;
    smp_regs.ttbr0 = (u64)l1;
    smp_regs.sctlr = sctlr;
    smp_smpen[0] = smp_check_smpen();
    for (u64 a = (u64)&smp_regs & ~63UL; a < (u64)&smp_regs + sizeof smp_regs; a += 64)
        __asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// CPUECTLR_EL1 (Cortex-A72, S3_1_C15_C2_1) bit 6 SMPEN: the core takes part
// in coherency. The Pi armstub sets it on every core and opens the register
// to EL2 (ACTLR_EL3); without SMPEN the cores' caches are not kept coherent.
// 1 = was set, 2 = was clear and is set now.
static int smp_check_smpen(void)
{
    u64 v;
    __asm__ volatile("mrs %0, S3_1_C15_C2_1" : "=r"(v));
    if (v & (1UL << 6)) return 1;
    __asm__ volatile("msr S3_1_C15_C2_1, %0; isb" : : "r"(v | (1UL << 6)));
    return 2;
}

int mmu_core_smpen(int core)
{
    if (core < 0 || core > 3) return 0;
    return __atomic_load_n(&smp_smpen[core], __ATOMIC_ACQUIRE);
}

// On a secondary core, MMU and caches off (smp.c's entry; its stack is in
// RAM, cleaned by core 0). Reads only smp_regs (cleaned to RAM by
// mmu_init) until the MMU is on; stores nothing shared before that.
void mmu_enable_secondary(void)
{
    u64 core;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(core));
    core &= 3;
    int smpen = smp_check_smpen();                       // before the caches join in
    dcache_invalidate_levels(1);                         // own L1 only
    __asm__ volatile(
        "msr mair_el2, %0\n"
        "msr tcr_el2, %1\n"
        "msr ttbr0_el2, %2\n"
        "isb\n"
        "tlbi alle2\n"                                 // this core's stale entries only
        "dsb nsh\n"
        "ic iallu\n"
        "dsb nsh\n"
        "isb\n"
        : : "r"(smp_regs.mair), "r"(smp_regs.tcr), "r"(smp_regs.ttbr0) : "memory");
    __asm__ volatile("msr sctlr_el2, %0; isb" : : "r"(smp_regs.sctlr) : "memory");
    // stored only now, with the caches on and coherent (an uncached store
    // could be lost under core 0's cached copy of the line)
    __atomic_store_n(&smp_smpen[core], smpen, __ATOMIC_RELEASE);
}
