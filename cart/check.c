/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "run.h"
#if defined(__x86_64__)
#include <stdio.h>
#include <stdlib.h>
#endif
static uint32_t play_digest=2166136261u;
static uint32_t platform_input(void){
    if(frame==7 || frame==114)return 16;
    if(frame==10)return 4;
    if(frame==58)return 8;
    return frame>=125?32:0;
}
static void platform_present(void){
    if(frame<6)return;
    for(unsigned y=0;y<240;y++)for(unsigned x=0;x<320;x++)
        play_digest=(play_digest^pixels[y][x])*16777619u;
#if defined(__x86_64__)
    if(frame==6 || frame==31){
        FILE *f=fopen(frame==6?"title.ppm":"play.ppm","wb");
        if(!f)exit(10);
        fprintf(f,"P6\n320 240\n255\n");
        for(unsigned y=0;y<240;y++)for(unsigned x=0;x<320;x++){
            uint32_t c=pixels[y][x];
            fputc(c>>16,f);fputc(c>>8,f);fputc(c,f);
        }
        fclose(f);
    }
#endif
}
static void platform_ready(void){passed=1;}
static unsigned hashes[2];
static int test_game(void){
    int rc=play_cart();
    hashes[0]=digest;hashes[1]=play_digest;
    return rc||frame!=125;
}
#if defined(__aarch64__)
void _start(void){
    int rc=test_game();
    register long fd __asm__("x0")=1;
    register void *buf __asm__("x1")=hashes;
    register long bytes __asm__("x2")=sizeof hashes;
    register long nr __asm__("x8")=64;
    __asm__ volatile("svc 0":"+r"(fd):"r"(buf),"r"(bytes),"r"(nr):"memory");
    fd=rc;nr=93;
    __asm__ volatile("svc 0"::"r"(fd),"r"(nr):"memory");
    __builtin_unreachable();
}
#elif defined(__arm__)
void _start(void){
    int rc=test_game();
    register int r0 __asm__("r0")=1;
    register void *r1 __asm__("r1")=hashes;
    register int r2 __asm__("r2")=sizeof hashes;
    register int r7 __asm__("r7")=4;
    __asm__ volatile("svc 0":"+r"(r0):"r"(r1),"r"(r2),"r"(r7):"memory");
    r0=rc;r7=1;
    __asm__ volatile("svc 0"::"r"(r0),"r"(r7):"memory");
    __builtin_unreachable();
}
#else
#include <string.h>
int main(void){
    _Alignas(16) uint8_t copy[65536];
    unsigned size=(uintptr_t)dusk_end-(uintptr_t)dusk_cart;
    if(size>sizeof copy)return 1;
    memcpy(copy,dusk_cart,size);
    for(unsigned n=0;n<size;n++)if(cart_select(copy,n,&services))return 2;
    struct cart_bundle *b=(void*)copy;
    struct cart_header *arm=(void*)(copy+32+b->asset_bytes);
    struct cart_header *pc=(void*)((uint8_t*)arm+b->arm_bytes);
#define REJECT(field,value) do {unsigned old=field;field=value; \
    if(cart_select(copy,size,&services))return 3;field=old;}while(0)
    REJECT(arm->target,3);
    REJECT(pc->entry,pc->image);
    REJECT(b->asset_bytes,0xfffffff0u);
    REJECT(services.v1.level,1);
    REJECT(pc->fixups,1);
    uint32_t *tail=(void*)(copy+size-16);
    if(tail[0]==0x58343650u){
        struct cart_header *a64=(void*)((uint8_t*)pc+tail[2]);
        REJECT(tail[1],2);
        REJECT(tail[3],0xfffffff0u);
        REJECT(pc->entry,tail[2]-48);
        REJECT(a64->target,CART_X64);
        REJECT(a64->image,0);
    }
    int rc=test_game();
    fwrite(hashes,1,sizeof hashes,stdout);
    return rc;
}
#endif
