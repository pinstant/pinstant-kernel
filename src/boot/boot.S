// boot.S - entry point for the Pi 4 / Pi 400 boot logo (AArch64)
//
// The VideoCore firmware loads this image at 0x80000 and releases core 0 at EL2.
// Cores 1-3 are parked in the firmware spin table, but we still guard on the core
// id so a stray non-core-0 landing here just spins. We run at EL2 (the arrival
// level) so the physical counter (cntpct_el0) is directly readable.

.section ".text.boot"   // linker puts this first in the image

.global _start

_start:
    // mpidr_el1 [1:0] = core id. Only core 0 runs the logo.
    mrs   x1, mpidr_el1
    and   x1, x1, #3
    cbnz  x1, .Lspin

#ifdef BOOT_WATCHDOG
    // Dev safety net: arm the PM watchdog (~15 s) before anything else. The
    // main loop keeps feeding it; any hang/crash -> full reset -> TFTP
    // refetch, so a refetch in the KVM's netboot.log also proves we ran.
    // Plain immediates only (works wherever we were loaded).
    movz  w1, #0x0024
    movk  w1, #0xFE10, lsl #16     // PM_WDOG 0xFE100024
    movz  w2, #0x0000
    movk  w2, #0x5a0F, lsl #16     // PASSWORD | 15 s (16-bit fraction ticks)
    str   w2, [x1]
    movz  w1, #0x001c
    movk  w1, #0xFE10, lsl #16     // PM_RSTC 0xFE10001C
    ldr   w3, [x1]
    and   w3, w3, #0xffffffcf      // clear WRCFG
    movz  w4, #0x0020
    movk  w4, #0x5a00, lsl #16     // PASSWORD | FULL_RESET
    orr   w3, w3, w4
    str   w3, [x1]
#endif

    // Enable FP/SIMD (clang emits NEON in the draw code) and the I-cache.
    // CPTR_EL2 = 0x33ff: RES1 bits, TFP=0 (no FP trap). CPACR_EL1.FPEN=3 too
    // in case anything runs at EL1. SCTLR_EL2.I (bit 12) is safe with MMU off.
    mov   x1, #(3 << 20)
    msr   cpacr_el1, x1
    mrs   x1, CurrentEL
    cmp   x1, #8
    b.ne  5f                       // not EL2: skip the _el2 registers
    mov   x1, #0x33ff
    msr   cptr_el2, x1
    mrs   x1, sctlr_el2
    orr   x1, x1, #(1 << 12)
    msr   sctlr_el2, x1
5:  isb

    // Set up the stack (top of the .stack section from the linker script).
    ldr   x1, =__stack_top
    mov   sp, x1

    // Exception vectors: a fault now lands in exc_handler() (which shows it in
    // the on-screen debug log) instead of jumping into the weeds.
    // (Only if we really are at EL2 - the handlers read the _el2 registers.)
    mrs   x1, CurrentEL
    cmp   x1, #8
    b.ne  1f
    adr   x1, vectors
    msr   vbar_el2, x1
    isb
1:

    // Clean the BSS section.
    ldr   x1, =__bss_start     // start address
    ldr   w2, =__bss_size      // size in 8-byte words
3:  cbz   w2, 4f               // done if zero
    str   xzr, [x1], #8
    sub   w2, w2, #1
    cbnz  w2, 3b               // loop

    // Jump to our main() in C (it must not return).
4:
    // x0 = the firmware's device tree (still untouched): sysboot.c reads
    // /chosen/bootloader/tryboot from it (agent E).
    ldr   x1, =boot_dtb_ptr
    str   x0, [x1]
    bl    main

.Lhalt:
    wfi
    b     .Lhalt

.Lspin:
    wfe
    b     .Lspin

.ltorg

// EL2 vector table: 16 slots of 0x80 bytes, 2 KB aligned. Every slot passes
// its index (0-15) to exc_handler(type, esr, elr, far), which never returns.
.macro vslot n
    .balign 0x80
    mov   x6, x30                 // the caller (a bad blr/br: its call site) and
    mov   x7, sp                  // the faulting sp, for the panic log
    mov   x0, #\n
    mrs   x1, esr_el2
    mrs   x2, elr_el2
    mrs   x3, far_el2
    mrs   x4, mpidr_el1           // fresh stack: sp may be what broke. Per core
    and   x4, x4, #3              // (exc_sp[], mmu.c): 0 = keep this core's sp
    adrp  x5, exc_sp
    add   x5, x5, :lo12:exc_sp
    ldr   x4, [x5, x4, lsl #3]
    cbz   x4, 1f
    mov   sp, x4
1:  mov   x4, x6
    mov   x5, x7
    bl    exc_handler
    b     .
.endm

.balign 0x800
vectors:
    .balign 0x80
    b     af_entry0            // access-flag faults in the game slot (mmu.c), else fatal
    vslot 1
    vslot 2
    vslot 3
    .balign 0x80
    b     af_entry4            // (the same for SPx)
    .balign 0x80
    b     bg_irq_entry         // IRQ (SPx): the background-tick timer (bgsched.c)
    vslot 6
    vslot 7
    vslot 8
    vslot 9
    vslot 10
    vslot 11
    vslot 12
    vslot 13
    vslot 14
    vslot 15
.ltorg
