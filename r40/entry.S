.syntax unified
.cpu cortex-a7
.arm
.section .entry,"ax"
.global _start
_start:
    // No previous stack assumed. Keep r0-r2 and the firmware stack for Linux.
    mov r3,sp
    ldr sp,=__stack
    push {r0-r3,r4,lr}
    ldr r0,=__bss_start
    ldr r1,=__bss_end
    mov r2,#0
1:  cmp r0,r1
    strlo r2,[r0],#4
    blo 1b
    bl r40_main
    pop {r0-r3,r4,lr}
    mov sp,r3
#ifdef STANDALONE
2:  wfi
    b 2b
#else
    // Resume at the second NOP of the known ARM zImage entry sequence.
    ldr pc,=0x40008004
#endif
.global ticks
ticks:
    isb
    mrrc p15,0,r0,r1,c14
    bx lr
