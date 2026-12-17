#ifndef MB_H
#define MB_H

#include "io.h"

// agent F hook (SMP stage 2): one property buffer per core, so two cores can
// fill theirs at once; mbox_call takes L_MBOX for the register exchange.
// `mbox` stays the name every caller uses.
extern volatile unsigned int mbox_bufs[4][64];
static inline unsigned int mbox_core(void)
{
    unsigned long m;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(m));
    return (unsigned int)(m & 3);
}
#define mbox (mbox_bufs[mbox_core()])

enum {
    MBOX_REQUEST  = 0
};

enum {
    MBOX_CH_POWER = 0,
    MBOX_CH_FB    = 1,
    MBOX_CH_VUART = 2,
    MBOX_CH_VCHIQ = 3,
    MBOX_CH_LEDS  = 4,
    MBOX_CH_BTNS  = 5,
    MBOX_CH_TOUCH = 6,
    MBOX_CH_COUNT = 7,
    MBOX_CH_PROP  = 8   // ARM -> VideoCore property channel
};

enum {
    MBOX_TAG_SETPOWER   = 0x28001,
    MBOX_TAG_SETCLKRATE = 0x38002,

    MBOX_TAG_SETPHYWH   = 0x48003,
    MBOX_TAG_SETVIRTWH  = 0x48004,
    MBOX_TAG_SETVIRTOFF = 0x48009,
    MBOX_TAG_SETDEPTH   = 0x48005,
    MBOX_TAG_SETPXLORDR = 0x48006,
    MBOX_TAG_GETFB      = 0x40001,
    MBOX_TAG_GETPITCH   = 0x40008,

    MBOX_TAG_LAST       = 0
};

unsigned int mbox_call(unsigned char ch);
unsigned int mbox_get_clock(unsigned int id);       // Hz
unsigned int mbox_get_max_clock(unsigned int id);   // Hz
unsigned int mbox_set_clock(unsigned int id, unsigned int hz);
unsigned int mbox_get_temp(void);                   // milli-degrees C
unsigned int mbox_get_throttled(void);              // get_throttled bits
#define MBOX_CLK_ARM  3
#define MBOX_CLK_CORE 4
#define MBOX_CLK_V3D  5
unsigned int mbox_get_min_clock(unsigned int id);       // Hz
unsigned int mbox_get_clock_measured(unsigned int id);  // Hz, measured

#endif
