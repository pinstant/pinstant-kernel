.syntax unified
.cpu cortex-a7
.arm
.section .entry,"ax"
.global _start
_start:
    mov r3,sp
    ldr sp,=__stack
    push {r0-r3,r4-r11,r12,lr}
    mrs r0,cpsr
    mrc p15,0,r1,c1,c0,0
    ldr r2,=__bss_start
    ldr r3,=__bss_end
    mov r4,#0
1:  cmp r2,r3
    strlo r4,[r2],#4
    blo 1b
    bl pocket
.global return_to_loader
return_to_loader:
    ldr sp,=__stack-56
    pop {r0-r3,r4-r11,r12,lr}
    mov sp,r3
#ifdef STANDALONE
2:  wfi
    b 2b
#else
    ldr pc,=0x40008004
#endif
.global ticks
ticks:
    isb
    mrrc p15,0,r0,r1,c14
    bx lr
