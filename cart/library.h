/* SPDX-License-Identifier: GPL-2.0-or-later
 * RAM-only development library. Never enter code outside the approved list. */
#pragma once
#include <string.h>
#include "../src/lib/sha256.h"
#include "run.h"
#define SLOT_BYTES 16384
#define SLOT_COUNT 2
static const struct approved_cart {uint32_t bytes, frames; uint8_t hash[32];} approved[]={
#include "approved.inc"
};
_Static_assert(sizeof approved/sizeof *approved==SLOT_COUNT,"test roster");
static uint8_t *library_base;
static unsigned installed,checked,active,focus,requested,prior,blocked,drawn;
static int stage_check;
static unsigned launch_count;
static void publish_code(uint8_t *,unsigned);
static unsigned device_input(void);
static void device_present(void);

/* The PC returns this in the authenticated status. The handheld uses USB. */
unsigned library_state(void){
    return installed | (checked<<2) | (active<<4) | ((launch_count&255)<<8);
}
static uint8_t *slot(unsigned index){return library_base+index*SLOT_BYTES;}
int library_accept(const void *data,unsigned n){
    if(!library_base || n>SLOT_BYTES || n<32 || active || requested)return 0;
    uint8_t hash[32];
    sha256(data,n,hash);
    for(unsigned i=0;i<SLOT_COUNT;i++){
        if(n!=approved[i].bytes || memcmp(hash,approved[i].hash,32))continue;
        if(installed&(1u<<i))return 1;
        uint8_t *dst=slot(i);
        memcpy(dst,data,n);
        sha256(dst,n,hash);
        if(memcmp(hash,approved[i].hash,32) || !cart_select(dst,n,&services))return 0;
        publish_code(dst,n);
        if(!installed)focus=i;
        installed|=1u<<i;
        return 1;
    }
    return 0;
}
/* 0 goes back to the library, 1 and 2 choose a particular cart. */
int library_choose(unsigned game){
    if(game>SLOT_COUNT || (game && !(installed&(1u<<(game-1)))))return 0;
    if(game!=active || !game)requested=game+1;
    return 1;
}
static void platform_ready(void){
    passed=(digest==approved[focus].frames);
}
static void platform_present(void){
    if(stage_check)return;
    device_present();
    if(active && !drawn){
        drawn=1;
        launch_count++;
        checked|=1u<<focus;
    }
}
static unsigned platform_input(void){
    unsigned keys=device_input();
    blocked&=keys;
    if(quit || requested)return 32;
    return keys & ~blocked;
}
static const uint8_t alpha[448]={
#include "letters.inc"
};
static void block(int x,int y,int w,int h,uint32_t c){rect(x,y,w,h,c<<8);}
static void word(int x,int y,const char *s,int z,uint32_t c){
    while(*s){
        const uint8_t *p=&alpha[7*(*s++-32)];
        for(int j=0;j<7;j++)for(int k=0;k<5;k++)
            if(p[j]&(16>>k))block(x+k*z,y+j*z,z,z,c);
        x+=z*6;
    }
}
static void panel(int x,int y,int w,int h,unsigned c){
    block(x+4,y,w-8,h,c);block(x+2,y+1,w-4,h-2,c);
    block(x+1,y+2,w-2,h-4,c);block(x,y+4,w,h-8,c);
}
static void cover(unsigned i,int x){
    unsigned color=i?0x62ebde:0xff9975;
    int ready=(installed>>i)&1;
    if(i==focus)panel(x-3,56,142,141,color);
    panel(x,59,136,135,0x1c243c);
    for(int j=0;j<77;j++)
        block(x+5,64+j,126,1,(i?0x101843:0x271339)+(i?0x000102:0x020000)*j);
    for(int j=0;j<32;j++)block(x+7+(j*73)%122,66+(j*17)%52,1,1,0xbcebfa);
    if(!i){
        for(int j=-21;j<=21;j++){
            int w=21;while(w*w+j*j>441)w--;
            if(j<4||j%4)block(x+68-w,95+j,w*2,1,0xffdd79-(j+21)*0x0201);
        }
        for(int k=0;k<126;k+=6){
            int h=5+(k*13)%17;
            block(x+5+k,120-h,6,h,0x2c1b42);
        }
        block(x+5,120,126,21,0x231938);
        for(int k=0;k<21;k++){
            int w=11+k*2;
            block(x+68-w,120+k,2*w,1,0xfc6589);
            block(x+70-w,120+k,2*w-4,1,0x452952);
        }
        block(x+57,126,22,10,0xf63d69);block(x+60,123,16,5,0x7af1ef);
        block(x+54,130,28,6,0xdc2457);block(x+55,130,8,2,0xffebad);block(x+73,130,8,2,0xffebad);
    }else{
        for(int k=0;k<4;k++){
            int a=x+20+k*29,b=77+(k*23)%33;
            block(a-4,b,9,1,0xffdb81);block(a,b-5,1,11,0xffdb81);
            block(a-1,b-1,3,3,0xfffee0);
        }
        for(int j=-16;j<=16;j++){
            int d=j<0?-j:j;
            block(x+68+j,97+d,1,21-d/2,d<5?0x63f8e6:0x32a5e0);
        }
        block(x+65,104,7,9,0x102551);block(x+61,120,15,4,0xff7154);
        block(x+65,123,7,9,0xffde88);
    }
    word(x+21,151,i?"STARFALL":"DUSK RUN",2,0xf3f6ff);
    word(x+21,176,ready?(i?"ARCADE":"RACING"):"WAITING FOR CART",1,ready?color:0x8994ae);
    if(ready)block(x+115,176,7,7,color);
}
static void draw_shelf(void){
    block(0,0,320,240,0x0c1224);
    for(int i=0;i<3;i++)block(17+6*i,16+3*i,4,17-6*i,0x67ebd4);
    word(42,18,"PINSTANT",2,0xf3f6ff);
    word(229,21,"CART LIBRARY",1,0x8fa6cd);
    block(16,44,288,1,0x25314e);
    cover(0,18);cover(1,166);
    word(16,215,"LEFT / RIGHT",1,0x98add0);
    word(112,215,"A / ENTER  PLAY",1,0x7af0d5);
    word(237,215,CART_TARGET==1?"B  EXIT":"ESC  EXIT",1,0xf6c892);
}
static int launch(unsigned i){
    uint8_t sha[32];
    sha256(slot(i),approved[i].bytes,sha);
    if(memcmp(sha,approved[i].hash,32))return 0;
    cart_entry e=cart_select(slot(i),approved[i].bytes,&services);
    if(!e)return 0;
    focus=i;frame=0;digest=2166136261u;passed=drawn=0;
    stage_check=1;
    int rc=e(&services.v1);
    stage_check=0;
    if(rc||!passed)return 0;
    active=i+1;
    rc=e(&services.v1);
    active=0;prior=~0u;
    return rc==0;
}
static void library_loop(void){
    prior=~0u;
    while(!quit){
        unsigned keys=device_input(),edge=keys&~prior;
        prior=keys;
        if(edge&32)break;
        if(edge&4)focus=0;
        if(edge&8)focus=1;
        if(edge&16)library_choose(focus+1);
        unsigned next=requested;requested=0;
        if(next>1){
            blocked=keys;
            if(!launch(next-2))installed&=~(1u<<(next-2));
        }else if(!quit){
            draw_shelf();
            device_present();
        }
    }
}
