#include "board.h"
#include "fb.h"
#include "draw.h"
#include "logo.h"
#include <stdlib.h>
extern void cpu_enter(void),cpu_leave(void),apps(unsigned),libc_heap_init(void*,size_t);
void run(unsigned keys){
    if((REPORT[1]&31)!=19 || (REPORT[2]&5))return;
    volatile unsigned *pt=(volatile unsigned*)0x43000000;
    // Short descriptors, client domain 0. Only I/O and DRAM are mapped.
    for(unsigned i=0;i<4096;i++){
        unsigned attrs=0;
        if(i>=0x10 && i<0x20)attrs=0x10416; // device, XN
        if(i>=0x400&&i<0x600)attrs=0x11412; // normal non-cacheable, XN
        if(i>=0x400&&i<0x430)attrs=0x1140e; // code/data, WB WA
        if(i>=0x450&&i<0x500)attrs=0x1141e; // heap, WB WA XN
        pt[i]=attrs?(i<<20)|attrs:0;
    }
    // Telemetry lives in the appended DTB. Cache lines are cleaned on return.
    syncmem();
    cpu_enter();
    REPORT[32]=1;
    libc_heap_init((void*)0x45000000,0x0b000000);
    apps(keys);
    REPORT[33]=libc_heap_used();
    REPORT[32]=2;
    cpu_leave();
}
