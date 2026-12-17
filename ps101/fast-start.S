.syntax unified
.arm
.section .entry,"ax"
.global _start
_start:
    b relocate
    .org 0x24
    .word 0x016f2818,0,image_length
    .ascii "PFS1"
    .word CORE_CRC,CORE_BYTES
relocate:
    @ L04 puts us at DEST. Move to the free U01 scratch area before
    @ loading the full kernel at DEST. Preserve the platform in r0.
    cpsid if
    adr r1,_start
    ldr r2,=base
    ldr r3,=image_length
1:  ldrb r4,[r1],#1
    strb r4,[r2],#1
    subs r3,r3,#1
    bne 1b
    dsb sy
    mov r4,#0
    mcr p15,0,r4,c7,c5,0
    dsb sy
    isb
    ldr pc,=relocated
relocated:
    ldr sp,=stack_top
    ldr r1,=bss_start
    ldr r2,=bss_end
2:  cmp r1,r2
    strlo r4,[r1],#4
    blo 2b
    bl run
    b .
