#include "board.h"
#include "fb.h"
#include "draw.h"
#include "logo.h"
#define SIZE ((479u<<16)|639u)
unsigned width=640,height=480,pitch=2560;
unsigned char *fb=(unsigned char*)0x44000000;
void center(const char *s,int y,unsigned c,int z){
    drawStringAA(s,(640-textWidthAA(s,z))/2,y,c,z);
}
static unsigned layer,addr,stride,fmt,original;
static void latch(void){syncmem();BE(0x870)|=1;syncmem();}
void flip(void){
    if(!original)return;
    BE(0x850+layer)=(uintptr_t)fb<<3;
    latch();
    fb=(unsigned char*)((uintptr_t)fb^0x200000u);
}
static int takeover(void){
    if(!(REG(0x01c20064)&(1<<12)))return 0;
    unsigned ctl=BE(0x800);
    if((ctl&3)!=3 || BE(0x808)!=SIZE)return 0;
    for(unsigned i=0;i<4;i++){
        if(!(ctl&(256u<<i))||BE(0x810+4*i)!=SIZE||BE(0x820+4*i))continue;
        if(BE(0x890+4*i)&6)continue;
        unsigned high=(BE(0x860)>>(8*i))&15;
        if(high!=0 && high!=2)continue;
        layer=4*i;
        addr=BE(0x850+layer);stride=BE(0x840+layer);fmt=BE(0x8a0+layer);
        REPORT[6]=i;REPORT[7]=addr;REPORT[8]=stride;REPORT[9]=fmt;REPORT[10]=high;
        BE(0x840+layer)=pitch*8;BE(0x8a0+layer)=9u<<8;
        original=1;flip();return 1;
    }
    return 0;
}
static unsigned c0,c1,c2,pu,pu2;
void board_restore(void){
    if(original){
        BE(0x850+layer)=addr;BE(0x840+layer)=stride;BE(0x8a0+layer)=fmt;latch();
        PE(0x1c)=pu;PE(0x20)=pu2;PE(8)=c2;PE(4)=c1;PE(0)=c0;syncmem();
    }
}
void pocket(unsigned cpsr,unsigned control){
    REPORT[0]=0x50494e32;REPORT[1]=cpsr;REPORT[2]=control;
    unsigned cpacr,actlr;
    __asm__ volatile("mrc p15,0,%0,c1,c0,2":"=r"(cpacr));
    __asm__ volatile("mrc p15,0,%0,c1,c0,1":"=r"(actlr));
    REPORT[3]=cpacr;REPORT[4]=actlr;REPORT[5]=ticks();
    REPORT[11]=REG(0x01c20060); REPORT[12]=REG(0x01c20088);
    clearScreen(0x0d0b10);logo_lockup_small(229,180,1000);
    center("Starting Pinstant Pocket",272,0xc55a81,3);
    if(!takeover())return;
    c0=PE(0);c1=PE(4);c2=PE(8);pu=PE(0x1c);pu2=PE(0x20);
    PE(0)=c0&0xff0f;PE(4)=0;PE(8)=c2&~255u;
    PE(0x1c)=(pu&0xf3)|0x55555504;PE(0x20)=(pu2&~15u)|5;
    syncmem();delay_ms(30);
    unsigned k=buttons();
    REPORT[13]=k;
#ifdef PROBE
    REPORT[14]=0x1234;
    if(REPORT[11]&(1u<<8)){
        for(unsigned i=0;i<16;i++)REPORT[16+i]=REG(0x1c0f000+4*i);
    }
    delay_ms(1000);
#else
#ifdef STANDALONE
    run(k);
#else
    if(!(k&KEY_B))run(k);
#endif
#endif
    board_restore();REPORT[15]=ticks();syncmem();
}
unsigned buttons(void){return ~PE(0x10)&0x3fff2;}
