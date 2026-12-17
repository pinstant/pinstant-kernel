.syntax unified
.arm
.section .entry,"ax"
.global _start
_start:
    cpsid if
    ldr sp, =stack_top
    mov r6,lr
    mov r7,r3
    ldr r3, =bss_start
    ldr r4, =bss_end
    mov r5,#0
1:  cmp r3,r4
    strlo r5,[r3],#4
    blo 1b
    ldr r4,=session_put
    str r7,[r4]
    ldr r4,=session_exit
    str r6,[r4]
    mov r3,r7
    bl run
.global finish
finish:
    ldr r4,=session_exit
    ldr pc,[r4]
.bss
.align 2
.global session_put
session_put: .space 4
session_exit: .space 4
