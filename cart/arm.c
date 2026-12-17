/* SPDX-License-Identifier: GPL-2.0-or-later
 * PS101 RAM library over U01 USB. No SD, flash or firmware writes. */
#include "board.h"
#include "profile.h"
#include "controls.h"
#include "../ps101/usb.c"
#include "library.h"
extern void cpu_init(void),return_u01(void);
static uint32_t last_tick,remote;
static int emu;
static uint8_t staging[SLOT_BYTES];
void cancel_upload(void){remote=0;}
static void report(const char *s){
    if(emu){
        while(*s)REG(0x09000000)=*s++;
        REG(0x09000000)=10;
    }else message(s);
}
static unsigned read_buttons(void){
    unsigned k=0;
    for(unsigned i=0;i<sizeof pad/sizeof *pad;i++){
        unsigned n=pad[i].row;
        unsigned v=*(volatile uint16_t *)(0x10011004u+4*n);
        if((v^pad[i].idle)&pad[i].bit)k|=1u<<pad[i].action;
    }
    return k;
}
static void publish_code(uint8_t *p,unsigned n){
    for(unsigned i=0;i<n;i+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c11,1"::"r"(p+i):"memory");
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
}
static void receive_cart(unsigned bytes){
    if(bytes<32 || bytes>SLOT_BYTES || active){report("REJECTED");return;}
    report("SEND");
    uint8_t buf[64];
    unsigned pos=0,start=REG(0x10008028);
    while(pos<bytes){
        feed();
        if(REG(0x10008028)-start>PS101_TICKS*4){report("TIMEOUT");return;}
        unsigned n=usb_read(buf);
        if(n>bytes-pos){report("REJECTED");return;}
        if(n){memcpy(staging+pos,buf,n);pos+=n;}
    }
    report(library_accept(staging,bytes)?"LOADED":"REJECTED");
}
static uint32_t device_input(void){
    if(emu){
        if(!installed){
            /* QEMU places external files in RAM independently of the executable. */
            if(!library_accept((void*)0x88000000,approved[0].bytes) ||
               !library_accept((void*)0x88100000,approved[1].bytes)){quit=1;return 0;}
            library_choose(1);
        }else if(active && drawn){
            library_choose(launch_count==1?2:launch_count==2?1:0);
        }else if(!active && launch_count==3)quit=1;
        return 0;
    }
    uint8_t buf[64];
    int n=usb_read(buf);
    if(n==4){
        if(buf[0]=='K')remote=buf[1]&60;
        if(buf[0]=='?'){
            char s[]="LIB 0000";
            for(int i=0;i<4;i++)s[7-i]="0123456789abcdef"[(library_state()>>(4*i))&15];
            report(s);
        }
        if(buf[0]=='P'&&buf[1]=='C')receive_cart(buf[2]+256u*buf[3]);
        if(!memcmp(buf,"SEL",3))report(library_choose(buf[3])?"SELECTED":"UNAVAILABLE");
        if(!memcmp(buf,"U01!",4))quit=1;
    }
    return remote|read_buttons();
}
static void device_present(void){
    volatile uint32_t *dst=(volatile uint32_t*)PS101_FB;
    for(unsigned y=0;y<240;y++){
        for(unsigned x=0;x<320;x++){
            unsigned c=pixels[y][x];
            unsigned v=((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
            dst[x]=dst[320+x]=v|(v<<16);
        }
        dst+=640;
    }
    __asm__ volatile("dsb sy":::"memory");
    if(emu)return;
    feed();
    while(REG(0x10008028)-last_tick<PS101_TICKS/30)poll();
    last_tick=REG(0x10008028);
}
void run(unsigned platform,unsigned crc,unsigned bytes,void(*log)(const char *)){
    emu=!bytes||platform==QEMU_ID;
    cpu_init();
    if(!emu){
        REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
        *(volatile uint16_t *)0x10011024u=1;
        configured=1;
        volatile uint32_t *menu=(volatile uint32_t*)PS101_MENU_FB;
        for(unsigned i=0;i<640*480/2;i++)menu[i]=0;
    }
    library_base=(uint8_t*)0x8a000000;
    report("CART LIBRARY");
    library_loop();
    if(emu)report(library_state()==0x30f?"LIBRARY PASS":"LIBRARY FAIL");
    report("CART END");
    if(!emu)return_u01();
    for(;;){}
}
