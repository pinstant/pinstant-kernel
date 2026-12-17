.syntax unified
.cpu cortex-a7
.arm
.fpu neon-vfpv4
.text
// MMU and caches are off at the handoff. Table is in a noncached section.
// r0 = false: invalidate. r0 = true: write back and invalidate, inner first.
cache_all:
    dsb sy
    mov r1,#0
1:  mcr p15,2,r1,c0,c0,0
    isb
    mrc p15,1,r2,c0,c0,0
    and r3,r2,#7
    add r3,r3,#4
    ubfx r4,r2,#3,#10
    clz r5,r4
2:  ubfx r6,r2,#13,#15
3:  orr r7,r1,r4,lsl r5
    orr r7,r7,r6,lsl r3
    cmp r0,#0
    mcreq p15,0,r7,c7,c6,2
    mcrne p15,0,r7,c7,c14,2
    subs r6,r6,#1
    bpl 3b
    subs r4,r4,#1
    bpl 2b
    dsb sy
    add r1,r1,#2
    cmp r1,#4
    blo 1b
    mov r0,#0
    mcr p15,2,r0,c0,c0,0
    isb
    bx lr
.global cpu_enter
cpu_enter:
    push {r4-r8,lr}
    ldr r8,=0x43004000
    mrc p15,0,r0,c1,c0,0
    str r0,[r8]
    mrc p15,0,r0,c2,c0,0
    str r0,[r8,#4]
    mrc p15,0,r0,c2,c0,2
    str r0,[r8,#8]
    mrc p15,0,r0,c3,c0,0
    str r0,[r8,#12]
    mrc p15,0,r0,c1,c0,2
    str r0,[r8,#16]
    mrc p15,0,r0,c12,c0,0
    str r0,[r8,#20]
    ldr r0,=vectors
    mcr p15,0,r0,c12,c0,0
    isb
    mov r0,#0
    bl cache_all
    mcr p15,0,r0,c8,c7,0
    mcr p15,0,r0,c7,c5,0
    mcr p15,0,r0,c7,c5,6
    mcr p15,0,r0,c2,c0,2
    ldr r1,=0x43000000
    mcr p15,0,r1,c2,c0,0
    mov r1,#1
    mcr p15,0,r1,c3,c0,0
    dsb sy
    isb
    ldr r0,[r8]
    orr r0,r0,#5
    orr r0,r0,#4096
    bic r0,r0,#2
    mcr p15,0,r0,c1,c0,0
    isb
    ldr r0,[r8,#16]
    orr r0,r0,#0xf00000
    mcr p15,0,r0,c1,c0,2
    isb
    mov r0,#0x40000000
    vmsr fpexc,r0
    mov r0,#0
    vmsr fpscr,r0
    pop {r4-r8,pc}
.global cpu_leave
cpu_leave:
    push {r4-r8,lr}
    mov r0,#0
    vmsr fpexc,r0
    bl restore_cp
    pop {r4-r8,pc}
restore_cp:
    mov r12,lr
    ldr r8,=0x43004000
    mov r0,#1
    bl cache_all
    ldr r0,[r8]
    dsb sy
    mcr p15,0,r0,c1,c0,0
    isb
    ldr r1,[r8,#4]
    mcr p15,0,r1,c2,c0,0
    ldr r1,[r8,#8]
    mcr p15,0,r1,c2,c0,2
    ldr r1,[r8,#12]
    mcr p15,0,r1,c3,c0,0
    ldr r1,[r8,#16]
    mcr p15,0,r1,c1,c0,2
    ldr r1,[r8,#20]
    mcr p15,0,r1,c12,c0,0
    mov r1,#0
    mcr p15,0,r1,c8,c7,0
    mcr p15,0,r1,c7,c5,0
    dsb sy
    isb
    bx r12
.balign 32
vectors:
    b fault
    b fault
    b fault
    b fault
    b fault
    b fault
    b fault
    b fault
fault:
    mov r9,lr
    mrs r10,cpsr
    cpsid aif,#19
    bl restore_cp
    ldr sp,=__stack-256
#ifndef STANDALONE
    ldr r0,=0x40600754
    str r9,[r0,#(124*4)]
    str r10,[r0,#(125*4)]
    mrc p15,0,r1,c5,c0,0
    str r1,[r0,#(126*4)]
    mrc p15,0,r1,c6,c0,0
    str r1,[r0,#(127*4)]
#endif
    bl board_restore
    b return_to_loader
