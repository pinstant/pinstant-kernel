/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared graphics and scripted startup check. Only the desktop reference
 * test links a cart. The device library loads independent files at runtime. */
#include "dual.h"
#ifndef PIN_LIBRARY
#ifndef CART_FILE
#define CART_FILE "dusk.pcart"
#endif
__asm__(".pushsection .text.cart,\"ax\",%progbits\n"
#ifdef CART_PAD
        ".balign 4096\n.space " CART_PAD "\n"
#else
        ".balign 16\n"
#endif
        "dusk_cart: .incbin \"" CART_FILE "\"\n"
        "dusk_end:\n"
        ".popsection\n");
extern const uint8_t dusk_cart[],dusk_end[];
#endif
static uint32_t pixels[240][320];
static uint32_t digest=2166136261u, frame;
static int passed,quit;
static uint32_t platform_input(void);
static void platform_present(void);
static void platform_ready(void);

static uint32_t CART_CALL input(void){
    if(quit)return 32;
    /* Title, start, left, release, right, release. Repeatable on all hosts. */
    static const unsigned script[]={0,16,4,0,8,0};
    if(frame<6)return script[frame];
    if(frame==6&&!passed){
        platform_ready();
        return 32;
    }
    return platform_input();
}
static void CART_CALL rect(float fx,float fy,float fw,float fh,uint32_t rgba){
    int x=fx,y=fy,r=x+(int)fw,b=y+(int)fh;
    if(x<0)x=0;
    if(r>320)r=320;
    if(y<0)y=0;
    if(b>240)b=240;
    for(int j=y;j<b;j++)for(int i=x;i<r;i++)pixels[j][i]=rgba>>8;
}
static void CART_CALL present_frame(void){
    if(frame<6){
        for(unsigned y=0;y<240;y++)for(unsigned x=0;x<320;x++)
            digest=(digest^pixels[y][x])*16777619u;
    }
    platform_present();
    frame++;
}
static struct cart_level2 services={
    {sizeof(struct cart_level2),1,2,CART_DRAW|CART_ASSETS,input,rect,present_frame},0,0
};
#ifndef PIN_LIBRARY
static int play_cart(void){
    unsigned size=(uintptr_t)dusk_end-(uintptr_t)dusk_cart;
    cart_entry e=cart_select(dusk_cart,size,&services);
    if(!e)return -2;
    int result=e(&services.v1);
    if(!passed || result)return -3;
    /* Fresh game state with real controls after the deterministic check. */
    if(!quit)return e(&services.v1);
    return 0;
}
#endif
