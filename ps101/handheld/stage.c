/* U01 runs this at 0x81000000. Chunks come from the owner's local PAK. */
#include "board.h"
#include "profile.h"
#include "services.h"
#include <string.h>
void run(unsigned platform,unsigned crc,unsigned bytes,void (*log)(const char *)) {
    (void)platform;(void)crc;
    if(bytes<=65540) return;
    unsigned off=REG(0x81010000);
    unsigned n=bytes-65540;
    if(off==0xfffffffe && n<=ENGINE_LIMIT){
        const void *src=(void*)0x81010004;
        memcpy((void*)ENGINE_BASE,src,n);
        if(!memcmp((void*)ENGINE_BASE,src,n))log("ENGINE OK");
        return;
    }
    if(off==~0u){
        if(REG(PS101_PAK)!=0x4b434150u){log("PAK EMPTY");return;}
        unsigned sum=~0u,table[256];
        for(unsigned i=0;i<256;i++){
            unsigned t=i;
            for(int b=0;b<8;b++) t=(t>>1)^((0u-(t&1))&0xedb88320u);
            table[i]=t;
        }
        for(unsigned i=0;i<PS101_PAK_BYTES;i++){
            if(!(i&16383))feed();
            sum=table[(sum^((unsigned char *)PS101_PAK)[i])&255]^(sum>>8);
        }
        if(~sum!=0x74e3b084u){log("PAK INCOMPLETE");return;}
        REG(PS101_PAK-4)=0x50414b31;
        log("PAK PRESENT");
        return;
    }
    if(off>=PS101_PAK_BYTES || n>PS101_PAK_BYTES-off)return;
    unsigned char *dst=(unsigned char *)(PS101_PAK+off);
    const unsigned char *src=(void *)0x81010004;
    for(unsigned i=0;i<n;) {
        unsigned block=n-i>16384?16384:n-i;
        feed();
        memcpy(dst+i,src+i,block);
        if(memcmp(dst+i,src+i,block))return;
        i+=block;
    }
    if(off+n==PS101_PAK_BYTES) REG(PS101_PAK-4)=0x50414b31;
    log("PAK CHUNK OK");
}
