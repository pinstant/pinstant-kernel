// Pinstant on the GA36-MB A33. Bare ARMv7, bootloader DRAM and panel timings.
#include <stdint.h>
#include "draw.h"
#include "fb.h"
#include "logo.h"
#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define BE(n) REG(0x01e60000u+(n))
#define PE(n) REG(0x01c20890u+(n))
#define SIZE ((479u<<16)|639u)
unsigned width=640,height=480,pitch=2560;
unsigned char *fb=(unsigned char *)0x44000000;
extern uint32_t ticks(void);
static inline void syncmem(void){__asm__ volatile("dsb sy":::"memory");}
static void center(const char *s,int y,unsigned c,int z){
    drawStringAA(s,(640-textWidthAA(s,z))/2,y,c,z);
}
static void icon(int x,int y,const char *s,int held){
    fillRoundRect(x,y,42,36,9,held?0xc55a81:0x302c39);
    drawStringAA(s,x+(42-textWidthAA(s,2))/2,y+10,0xffffff,2);
}
static void keys(unsigned k){
    icon(91,260,"UP",k&512);icon(91,340,"DN",k&256);
    icon(46,300,"L",k&128);icon(136,300,"R",k&64);
    icon(507,260,"X",k&2048);icon(507,340,"B",k&8192);
    icon(462,300,"Y",k&1024);icon(552,300,"A",k&4096);
    icon(270,300,"SEL",k&32);icon(328,300,"ST",k&16);
}
static void paint(void){
    clearScreen(0x0d0b10);
    logo_lockup_small(229,47,1000);
    center("Native hardware test",126,0xffffff,5);
    center("R40    /    Allwinner A33    /    ARMv7",180,0xd298b0,3);
    fillRect(46,225,548,1,0x393141);
    keys(0);
#ifdef STANDALONE
    center("Bare metal    /    Controller input",414,0xf0edf4,2);
#else
    center("Press START to continue to goodluckOS",407,0xf0edf4,2);
#endif
}
// Only switch scanout on a panel already brought up by U-Boot.
// The backend stores pitch and layer addresses in bits.
static unsigned layer,addr,stride,fmt,hi;
static void latch(void){syncmem();BE(0x870)|=1;syncmem();}
static int takeover(void){
    if(!(REG(0x01c20064)&(1<<12)))return 0;
    unsigned ctl=BE(0x800);
    if((ctl&3)!=3 || BE(0x808)!=SIZE)return 0;
    for(unsigned i=0;i<4;i++){
        if(!(ctl&(256u<<i))||BE(0x810+4*i)!=SIZE||BE(0x820+4*i))continue;
        if(BE(0x890+4*i)&6)continue;
        layer=4*i;
        addr=BE(0x850+layer);stride=BE(0x840+layer);fmt=BE(0x8a0+layer);hi=BE(0x860);
        unsigned high=(hi>>(8*i))&15;
        if(high!=0 && high!=2)continue;
        BE(0x840+layer)=pitch*8;
        BE(0x8a0+layer)=9u<<8;
        BE(0x850+layer)=(uintptr_t)fb<<3;
        latch();return 1;
    }
    return 0;
}
static void restore(void){
    BE(0x850+layer)=addr;BE(0x840+layer)=stride;BE(0x8a0+layer)=fmt;latch();
}
void r40_main(void){
    paint();
    if(!takeover())return;
    // Temporarily select active-low input with pull-ups on PE4..PE13.
    unsigned c0=PE(0),c1=PE(4),pu=PE(0x1c);
    PE(0)=c0&0xffff;PE(4)=c1&0xff000000;
    PE(0x1c)=(pu&0xf00000ff)|0x05555500;
    syncmem();
    unsigned start=ticks(),previous=0,last=0,armed=0,active=0;
    for(unsigned loops=0;;loops++){
        unsigned now=ticks(),dt=now-start;
#ifndef STANDALONE
        if(dt>=240000000u || loops>=250000000u)break;
#endif
        if(now-last<240000u)continue;
        last=now;
        unsigned k=(~PE(0x10))&0x3ff0;
        if(!(k&16))armed=1;
#ifndef STANDALONE
        if(armed&&(k&16)&&dt>12000000u)break;
        unsigned left=dt/480000u;
        fillRect(70,445,500,4,0x352731);
        fillRect(70,445,500-left,4,0xc55a81);
#else
        unsigned left=(dt/480000u)%500;
        fillRect(70,445,500,4,0x352731);
        fillRect(70,445,left,4,0xc55a81);
#endif
        if(k==previous && k!=active){keys(k);active=k;}
        previous=k;syncmem();
    }
    PE(0x1c)=pu;PE(4)=c1;PE(0)=c0;restore();
}
