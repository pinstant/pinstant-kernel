// A separately loaded ARMv7 cartridge engine. Only execute the tested build.
#include "pocket.h"
#include "ff.h"
#include "../../src/lib/sha256.h"
#define IMAGE ((unsigned char*)0x42100000)
#define DIGEST "d14785ed7b91d5f2ad90f62468e990ee5b5bb00ffb7022d469e61664c8b10765"
#define SNES_DIGEST "bb6a1120560eeee5744e0a38c42c8b073e98bfc59aa087f8a3c0f70c46479ea0"
static int snes;
static unsigned frame,limit,start,changed;
static int input(void){
    const unsigned md[]={UP,DOWN,LEFT,RIGHT,X,KEY_A,KEY_B,L1,Y,R1,START,SELECT};
    const unsigned sn[]={KEY_B,Y,SELECT,START,UP,DOWN,LEFT,RIGHT,KEY_A,X,L1,R1};
    const unsigned *keys=snes?sn:md;
    if(limit&&frame>=limit)return -1;
    start=ticks();
    unsigned k=limit?(frame==90?START:frame==120?KEY_A:0):buttons();
    if((k&FN)||(k&(L1|R1))==(L1|R1))return -1;
    unsigned pad=0;
    for(unsigned j=0;j<12;j++)if(k&keys[j])pad|=1u<<j;
    return pad;
}
static void display(const uint32_t *src,unsigned w,unsigned h,unsigned pitch){
    frame++;
    if(!w||!h||w>512||h>480||pitch<w||pitch>512)return;
    unsigned *dst=(unsigned*)fb;
    for(unsigned y=0;y<480;y++){
        const unsigned *row=src+pitch*(y*h/480);
        for(unsigned x=0;x<320;x++){
            unsigned c=row[x*w/320];
            if(limit&&frame>60&&(c&0xffffff)!=(src[0]&0xffffff))changed=1;
            *dst++=c;*dst++=c;
        }
    }
    flip();
    if(!limit)while(ticks()-start<400400u);
}
struct player {
    unsigned version;
    void *(*allocate)(size_t,size_t);
    void (*release)(void *);
    int (*input)(void);
    void (*display)(const uint32_t *,unsigned,unsigned,unsigned);
};
static const struct player api={1,calloc,free,input,display};
int cartridge_play(int index,unsigned frames){
    snes=!strcmp(library_format(index),"sfc");
    FIL f;UINT n=0;
    if(f_open(&f,snes?"0:/pinstant/snes.arm":"0:/pinstant/megadrive.arm",FA_READ)!=FR_OK)return 0;
    unsigned size=f_size(&f);
    int ok=size>=4&&size<=0x700000&&f_read(&f,IMAGE,size,&n)==FR_OK&&n==size;
    f_close(&f);
    if(!ok)return 0;
    unsigned char hash[32];char text[65];
    sha256(IMAGE,n,hash);sha256_hex(hash,text);
    if(strcmp(text,snes?SNES_DIGEST:DIGEST))return 0;
    memset(IMAGE+n,0,0x700000-n);
    for(uintptr_t p=(uintptr_t)IMAGE;p<(uintptr_t)IMAGE+n;p+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c11,1"::"r"(p):"memory");
    syncmem();
    __asm__ volatile("mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
    const unsigned char *rom=library_open(index,&size);
    if(!rom)return 0;
    limit=frames;frame=changed=0;
    if(!limit)release(KEY_A|START);
    ok=((int(*)(const struct player*,const unsigned char*,unsigned))IMAGE)(&api,rom,size);
    library_close();
    if(!limit)release(FN|L1|R1);
    return ok&&(!frames||changed);
}
