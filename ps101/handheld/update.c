/* SPDX-License-Identifier: GPL-2.0-or-later
 * Only the main dashboard loop enters this path. No host-supplied helper,
 * filename or raw sector command is accepted. Use the same guarded FAT
 * transaction as recovery and the dashboard's existing storage driver. */
#include "../board.h"
#include "../../cart/shelf.h"
#include "../../cart/verify.h"
#include <stdio.h>
extern void message(const char *);
extern int usb_read(uint8_t *);
extern void network_stop(void);
extern int cart_fullscreen;

static void progress(int row,const char *s){
    line(row,s);
    message(s);
}
static void number(int row,const char *label,uint32_t n){
    char s[56];
    snprintf(s,sizeof s,"%s %08X",label,(unsigned)n);
    progress(row,s);
}
#define line progress
#define value number
#define DASH_INSTALL
#include "../card-install.c"
#undef line
#undef value

int updating;
static unsigned char *const buf=(void*)0x81010000u; /* reserved, uncached */
static int receive(unsigned char *dst,unsigned bytes,unsigned *events){
    unsigned start=REG(0x10008028),initial=*events;
    while(bytes){
        unsigned char packet[64];
        feed();
        int count=usb_read(packet);
        unsigned now=REG(0x10008028);
        if(*events!=initial || now-start>8*PS101_TICKS || (unsigned)count>bytes)return 0;
        if(!count)continue;
        memcpy(dst,packet,count);
        dst+=count;bytes-=count;start=now;
    }
    return 1;
}
static unsigned current_crc(void){
    if(!bank_open(0))return 0;
    int n=bank_read(ACTIVE,buf,32768);
    bank_close();
    if(n<88||!header_ok(buf,n)||!valid_ram(buf+24,n-24,get32(buf+12)))return 0;
    return get32(buf+12);
}
static void reply(const char *status,unsigned crc){
    char s[56];
    snprintf(s,sizeof s,"SDU %s %08X",status,crc);
    message(s);
}
int ps101_update(int request,unsigned *events){
    unsigned old=current_crc();
    if(!old){message("SDU CARD ERROR");return 0;}
    if(request=='?'){reply("CURRENT",old);return 0;}
    reply("READY",old);
    unsigned char length[4];
    if(!receive(length,4,events)){message("SDU TIMEOUT");return 0;}
    unsigned n=get32(length);
    if(n<12+16+88+256||n>MAX_KERNEL){message("SDU LENGTH");return 0;}
    message("SDU SEND");
    if(!receive(buf,n,events)){message("SDU INCOMPLETE");return 0;}
    feed();
    const BYTE *plan=buf+12;
    unsigned bytes=n-12-256,apply=get32(buf+8);
    if(memcmp(buf,"PS101UP1",8)||apply>1||memcmp(plan,"UP01",4)||
       get32(plan+4)!=3||get32(plan+8)||get32(plan+12)!=old||
       memcmp(plan+16+72,"PFS1",4)||!trusted(buf,n)){
        message("SDU REJECTED");return 0;
    }
    feed();
    unsigned target=get32(plan+16+12);
    if(!apply){reply("SIGNED",target);return 0;}
    if(old==target){reply("UNCHANGED",target);return 0;}
    network_stop();
    fast_stop();
    cart_fullscreen=1;
    updating=1;
    const char *error=sd_init();
    if(!error)error=install(plan,bytes);
    f_mount(NULL,"",0);
    updating=0;
    if(error){message("SDU FAILED");message(error);return 0;}
    reply("VERIFIED",target);
    message("REBOOTING");
    feed();delay(1000000);
    REG(0x10007000)=(REG(0x10007000)&~0xc9u)|0x22000004;
    REG(0x10007024)|=2;
    __asm__ volatile("dsb sy" ::: "memory");
    REG(0x10007014)=0x1209;
    __asm__ volatile("dsb sy" ::: "memory");
    delay(1000000);
    message("SDU RESET FAILED");
    return 0;
}
