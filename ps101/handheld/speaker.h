/* SPDX-License-Identifier: GPL-2.0-or-later
 * PS101 only. MT6323 internal speaker, with no GPIO changes. */
#pragma once
#include "pmic.h"
#include "dl1.h"
static int put16(unsigned reg,unsigned v){
    if(!wait_state(0))return 0;
    WACS_CMD=0x80000000u|(reg<<15)|v;
    __asm__ volatile("dsb sy":::"memory");
    return wait_state(0);
}
static void pause_ms(unsigned ms){
    unsigned t=REG(0x10008028);
    for(unsigned i=0;i<4000000&&REG(0x10008028)-t<13000*ms;i++){}
}
static int healthy(void){
    unsigned v;
    return read16(0x5e,&v)&&!(v&0xc000);
}
static const unsigned regs[]={0x100,0x102,0x108,0x52,0x56,0x64,0x6a,0x700,0x708,0x70c,0x70e};
static const unsigned expected[]={0x2023,3,0x3ff,0,0x14,0x2000,0,0x6010,0,0x1c32,0};
static int ready_state(void){
    for(unsigned i=0;i<sizeof regs/sizeof *regs;i++){
        unsigned x;
        if(!read16(regs[i],&x)||x!=expected[i])return 0;
    }
    return healthy();
}
static unsigned old_rate,old_if,old_en,have_state;
static int latch(void){
    unsigned v;
    return read16(0x4016,&v)&&put16(0x4016,(v&~0x100u)|(((v&1)^1)<<8));
}
static int codec_on(void){
    unsigned v;
    have_state=0;
    if(!put16(0x10c,0x100))return 0;
    pause_ms(1);
    if(!read16(0x4000,&old_en)||old_en&3||!read16(0x4002,&old_rate)||
       !read16(0x4024,&old_if))return 0;
    have_state=1;
    if(!put16(0x4024,0x8330)||!put16(0x4002,(old_rate&~15u)|10)||!latch()||
       !put16(0x4000,old_en|1))return 0;
    pause_ms(2);
    return read16(0x4000,&v)&&(v&1)&&read16(0x4024,&v)&&v==0x8330;
}
static void codec_off(void){
    if(have_state){put16(0x4000,old_en);put16(0x4024,old_if);put16(0x4002,old_rate);latch();}
    put16(0x10a,0x100);
}
static unsigned trim;
static int amp_on(void){
    if(!put16(0x70e,0x2400)||!put16(0x70c,0xb7f6)||
       !put16(0x700,0x7010)||!put16(0x708,0x14))return 0;
    pause_ms(10);
    if(!put16(0x70e,0x3550)||!put16(0x10c,14)||!put16(0x56,0x214)||
       !put16(0x64,0x400)||!put16(0x52,0x3008)||!put16(0x52,0x3009))return 0;
    pause_ms(5);
    if(!read16(0x54,&trim))return 0;
    if(!healthy()||!put16(0x52,0x3000)||!put16(0x52,0x3005)||!put16(0x6a,0xa00))return 0;
    pause_ms(1);
    for(unsigned g=0x3560;g<=0x35b0;g+=16){
        if(!healthy()||!put16(0x70e,g))return 0;
        pause_ms(1);
    }
    return healthy();
}
static void amp_off(void){
    unsigned gain;
    if(healthy()&&read16(0x70e,&gain)&&gain<=0x35b0)
        while(gain>=0x3560){gain-=16;put16(0x70e,gain);pause_ms(1);}
    put16(0x52,0);put16(0x6a,0);put16(0x56,0x14);put16(0x64,0x2000);
    put16(0x10a,14);
    put16(0x70e,0x2500);put16(0x70c,0xf7f2);put16(0x708,0);
    put16(0x700,0x6010);put16(0x70c,0x1c32);put16(0x70e,0);
}
static const unsigned offsets[]={0,0x24,0x28,0x34,0x6c,0x108,0x10c,0x124,0x260,0x264,0x4c4};
static unsigned saved[sizeof offsets/sizeof *offsets];
static void route_on(void){
    for(unsigned i=0;i<sizeof offsets/sizeof *offsets;i++)saved[i]=DL1_REG(offsets[i]);
    DL1_REG(0)=0x60004000u;
    DL1_REG(0x24)=1u<<21;DL1_REG(0x28)=1u<<6;
    DL1_REG(0x6c)=saved[4]&~24u;
    DL1_REG(0x260)=DL1_REG(0x264)=0;
    DL1_REG(0x108)=0x83001802;DL1_REG(0x10c)=0xf74f0000;
    DL1_REG(0x34)=0xa08;
    DL1_REG(0x108)|=1;DL1_REG(0x34)|=1;
    DL1_REG(0x124)|=1;DL1_REG(0x4c4)&=~16u;
}
static void route_off(void){
    DL1_REG(0x108)&=~1u;DL1_REG(0x34)&=~1u;DL1_REG(0x124)&=~1u;
    for(unsigned i=sizeof offsets/sizeof *offsets;i;i--)DL1_REG(offsets[i-1])=saved[i-1];
}
static int speaker_ready(void){
    return ready_state()&&!(REG(0x10001048)&32)&&DL1_REG(0)==0x80394038&&
        !DL1_REG(0x24)&&!DL1_REG(0x28)&&!DL1_REG(0x34)&&!DL1_REG(0x124)&&!DL1_REG(0x10);
}
