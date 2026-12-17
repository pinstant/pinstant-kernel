.syntax unified
.arm
// AAPCS 64-bit quotient in r0:r1 and remainder in r2:r3.
.global __aeabi_uldivmod
__aeabi_uldivmod:
    orrs r12,r1,r3
    bne wide_div
    udiv r12,r0,r2
    mls r2,r12,r2,r0
    mov r0,r12
    bx lr
wide_div:
    push {r4-r7}
    mov r4,#0
    mov r5,#0
    mov r6,#64
1:  adds r0,r0,r0
    adcs r1,r1,r1
    adcs r4,r4,r4
    adc r5,r5,r5
    cmp r5,r3
    cmpeq r4,r2
    blo 2f
    subs r4,r4,r2
    sbc r5,r5,r3
    orr r0,r0,#1
2:  subs r6,r6,#1
    bne 1b
    mov r2,r4
    mov r3,r5
    pop {r4-r7}
    bx lr
.global __aeabi_ldivmod
__aeabi_ldivmod:
    push {r4-r6,lr}
    eor r4,r1,r3
    mov r5,r1
    cmp r1,#0
    bge 1f
    rsbs r0,r0,#0
    rsc r1,r1,#0
1:  cmp r3,#0
    bge 2f
    rsbs r2,r2,#0
    rsc r3,r3,#0
2:  bl __aeabi_uldivmod
    cmp r4,#0
    bge 3f
    rsbs r0,r0,#0
    rsc r1,r1,#0
3:  cmp r5,#0
    bge 4f
    rsbs r2,r2,#0
    rsc r3,r3,#0
4:  pop {r4-r6,pc}
