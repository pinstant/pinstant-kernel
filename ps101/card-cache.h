/* U01 runs uncached. Enable instruction fetch caching for the helper
 * only. All data stays uncached, including the card buffers and USB. */
static unsigned control;
static void card_fast(void){
    unsigned *tt=(unsigned*)0x82500000;
    for(unsigned i=0;i<4096;i++){
        unsigned attr=(i>=0x800&&i<0xc00)?(i==0x810?0x100c:0x1000):
            (i>=0x100&&i<0x120?0x414:0);
        tt[i]=attr?(i<<20)|0x402|attr:0;
    }
    __asm__ volatile("mrc p15,0,%0,c1,c0,0":"=r"(control));
    __asm__ volatile(
        "dsb sy\n"
        "mcr p15,0,%0,c2,c0,2\n"
        "mcr p15,0,%1,c2,c0,0\n"
        "mcr p15,0,%2,c3,c0,0\n"
        "mcr p15,0,%0,c8,c7,0\n"
        "mcr p15,0,%0,c7,c5,0\n"
        "dsb sy\n isb\n"
        "mcr p15,0,%3,c1,c0,0\n isb"::"r"(0),"r"(tt),"r"(1),"r"(control|4097):"memory");
}
static void card_leave(void){
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c1,c0,0\n isb\n mcr p15,0,%1,c7,c5,0\n dsb sy\n isb"::"r"(control),"r"(0):"memory");
}
