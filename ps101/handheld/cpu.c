#include "board.h"
/* ARMv7 short descriptors, section-based identity map. Keep the inherited
 * display uncached. Only the image, its stack, PAK and heap are cacheable. */
static unsigned table[4096] __attribute__((aligned(16384)));
void cpu_init(void) {
    for(unsigned i=0;i<4096;i++) {
        unsigned attr=0;
        if(i>=0x800 && i<0x9ff) attr=0x1000|((i>=0x840 && i<0x9e0)?12:0);
        else if(i>=0xbf9 && i<0xc00) attr=0x1010;
        else if((i>=0x100 && i<0x120)||i==0x130||i==0x180||i==0x90) attr=0x414;
        table[i]=attr?(i<<20)|0x402|attr:0;
    }
    unsigned reg;
    __asm__ volatile(
        "dsb sy\n"
        "mcr p15,0,%1,c2,c0,2\n"
        "mcr p15,0,%2,c2,c0,0\n"
        "mcr p15,0,%3,c3,c0,0\n"
        "mcr p15,0,%1,c8,c7,0\n"
        "mcr p15,0,%1,c7,c5,0\n"
        "dsb sy\n isb\n"
        "mrc p15,0,%0,c1,c0,0\n"
        "orr %0,%0,#5\n"
        "orr %0,%0,#4096\n"
        "mcr p15,0,%0,c1,c0,0\n"
        "isb" : "=&r"(reg) : "r"(0),"r"(table),"r"(1) : "memory");
}
