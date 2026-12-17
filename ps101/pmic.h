#pragma once
#include "board.h"
#define WACS_CMD REG(0x1000d09c)
#define WACS_DATA REG(0x1000d0a0)
#define WACS_CLEAR REG(0x1000d0a4)
static int wait_state(unsigned target) {
    for (unsigned i=0;i<300000;i++) {
        unsigned state=WACS_DATA;
        if (!(state&(1u<<21))) return 0;
        if (((state>>16)&7)==target) return 1;
    }
    return 0;
}
static int read16(unsigned reg, unsigned *out) {
    if (!wait_state(0)) return 0;
    WACS_CMD=reg<<15;
    if (!wait_state(6)) return 0;
    *out=WACS_DATA&65535;
    WACS_CLEAR=1;
    __asm__ volatile("dsb sy" ::: "memory");
    return wait_state(0);
}
static int set_bit(unsigned reg,unsigned bit) {
    unsigned prev,after;
    if (!read16(reg,&prev)) return 0;
    if (prev&bit) return 1;
    WACS_CMD=0x80000000u|(reg<<15)|prev|bit;
    __asm__ volatile("dsb sy" ::: "memory");
    return read16(reg,&after) && (after&bit);
}
