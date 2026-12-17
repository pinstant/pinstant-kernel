/* SPDX-License-Identifier: GPL-2.0-or-later
 * MT6592 digital playback. Caller supplies the route and a running GPT.
 * No codec, external amp or pin changes. */
#pragma once
#include "board.h"
#include "dual.h"
#define DL1_REG(off) REG(0x11220000u+(off))
static uint32_t dl1_ring[8192] __attribute__((aligned(128)));
static struct {
    unsigned base,end,mode,head,queued,played,gaps,last;
    int active,started;
} dl1;
static void dl1_clean(unsigned start,unsigned count){
    for(unsigned i=0;i<count+(start&7);i+=8){
        unsigned p=(unsigned)&dl1_ring[((start&~7u)+i)&8191];
        __asm__ volatile("mcr p15,0,%0,c7,c10,1"::"r"(p):"memory");
    }
    __asm__ volatile("dsb sy":::"memory");
}
static int CART_CALL dl1_open(uint32_t rate,uint32_t channels){
    if(dl1.active||rate!=48000||channels!=2||(REG(0x10001048)&32)||
       (DL1_REG(0)&4)||DL1_REG(0x10))return -1;
    dl1.base=DL1_REG(0x40);dl1.end=DL1_REG(0x48);dl1.mode=DL1_REG(0x14);
    for(unsigned i=0;i<8192;i++)dl1_ring[i]=0;
    dl1_clean(0,8192);
    dl1.head=dl1.queued=dl1.played=dl1.gaps=dl1.started=0;
    DL1_REG(0x40)=(unsigned)dl1_ring;
    DL1_REG(0x48)=(unsigned)dl1_ring+sizeof dl1_ring-1;
    DL1_REG(0x14)=(dl1.mode&~0x20000fu)|10;
    dl1.active=1;
    return 48000;
}
static int CART_CALL dl1_close(void){
    if(!dl1.active)return 0;
    DL1_REG(0x10)=0;
    __asm__ volatile("dsb sy":::"memory");
    delay(10000);
    DL1_REG(0x14)=dl1.mode;
    DL1_REG(0x40)=dl1.base;DL1_REG(0x48)=dl1.end;
    dl1.active=0;
    return 0;
}
static int CART_CALL dl1_write(const void *data,uint32_t n){
    if(!dl1.active||!data)return -1;
    const int16_t *src=data;
    if(dl1.started){
        unsigned now=REG(0x10008028),pos=DL1_REG(0x44)-(unsigned)dl1_ring;
        if(now-dl1.last>2080000)return -1;
        if(pos>=sizeof dl1_ring)return 0;
        unsigned used=(pos/4-dl1.head)&8191;
        if(used){
            dl1.last=now;dl1.played+=used;
            for(unsigned i=0;i<used;i++)dl1_ring[(dl1.head+i)&8191]=0;
            dl1_clean(dl1.head,used);
            dl1.head=pos/4;
            if(used>dl1.queued){dl1.queued=256;dl1.gaps++;}
            else dl1.queued-=used;
        }
    }
    if(n>4096-dl1.queued)n=4096-dl1.queued;
    unsigned first=dl1.head+dl1.queued;
    for(unsigned i=0;i<n;i++)
        dl1_ring[(first+i)&8191]=(uint16_t)src[i*2]|((unsigned)(uint16_t)src[i*2+1]<<16);
    dl1_clean(first,n);
    dl1.queued+=n;
    if(!dl1.started&&dl1.queued>=1536){
        dl1.last=REG(0x10008028);
        DL1_REG(0x10)=3;
        dl1.started=1;
    }
    return n;
}
