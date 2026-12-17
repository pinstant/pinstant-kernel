.syntax unified
.arm
.fpu neon-vfpv4
.section .entry,"ax"
.global _start
_start:
    b reset
    .org 0x24
    .word 0x016f2818,0,image_length
reset:
    cpsid if
    ldr sp,=stack_top
    mrc p15,0,r4,c1,c0,2
    orr r4,r4,#0xf00000
    mcr p15,0,r4,c1,c0,2
    isb
    mov r4,#0x40000000
    vmsr fpexc,r4
    mov r4,#0
    vmsr fpscr,r4
    ldr r5,=bss_start
    ldr r6,=bss_end
1:  cmp r5,r6
    strlo r4,[r5],#4
    blo 1b
    ldr r5,=monitor_pc
    str lr,[r5]
    bl run
    b .
.align 2
monitor_pc: .word 0
.global return_u01
return_u01:
    ldr r3,monitor_pc
    ldr r0,=0x80008000
    sub r0,r3,r0
    cmp r0,#0x8000
    bxhs lr
    @ No persistent writes in the RAM session. Discard dirty application
    @ data after switching to identity-mapped uncached execution. U01 and
    @ GPU scratch have been uncached throughout. No stack after this point.
    cpsid if
    dsb sy
    mrc p15,0,r0,c1,c0,0
    bic r0,r0,#5
    bic r0,r0,#4096
    mcr p15,0,r0,c1,c0,0
    isb
    mov r0,#0
    mrc p15,1,r1,c0,c0,1
    ubfx r1,r1,#24,#3
    lsl r1,r1,#1
2:  cmp r0,r1
    bhs 5f
    mcr p15,2,r0,c0,c0,0
    isb
    mrc p15,1,r4,c0,c0,0
    and r5,r4,#7
    add r5,r5,#4
    ubfx r6,r4,#3,#10
    clz r7,r6
3:  ubfx r8,r4,#13,#15
4:  orr r9,r0,r6,lsl r7
    orr r9,r9,r8,lsl r5
    mcr p15,0,r9,c7,c6,2
    subs r8,r8,#1
    bpl 4b
    subs r6,r6,#1
    bpl 3b
    dsb sy
    add r0,r0,#2
    b 2b
5:  mov r0,#0
    mcr p15,2,r0,c0,c0,0
    mcr p15,0,r0,c7,c5,0
    mcr p15,0,r0,c8,c7,0
    dsb sy
    isb
    bx r3
.text
.global setjmp
setjmp:
    stmia r0!,{r4-r11,sp,lr}
    vstmia r0!,{d8-d15}
    mov r0,#0
    bx lr
.global longjmp
longjmp:
    ldmia r0!,{r4-r11,sp,lr}
    vldmia r0!,{d8-d15}
    cmp r1,#0
    moveq r1,#1
    mov r0,r1
    bx lr
