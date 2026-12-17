/* SPDX-License-Identifier: GPL-2.0-or-later
 * Only linked into the U01 test with a hash-pinned local SDK fixture.
 * Internal audio writeback captures DL1. No ADC or microphone input. */
__asm__(".pushsection .text.fixture,\"ax\",%progbits\n.balign 16\n"
        "fixture: .incbin \"../../out/engine2/org.pinstant.tidepool-4.pcart\"\n"
        "fixture_end:\n.popsection\n");
extern unsigned char fixture[],fixture_end[];
#ifdef SPEAKER_TEST
#include "audio.c"
#endif
static unsigned pool[16384],sent[131072];
static volatile unsigned received[131072] __attribute__((aligned(128)));
static unsigned t0,frames,offered;
static void *CART_CALL reserve_audio(unsigned n){return n<=sizeof pool?pool:NULL;}
static void CART_CALL release_audio(void *p){}
static uint32_t CART_CALL controls(void){
#ifdef SPEAKER_TEST
    return frames>=165?32:frames%24==9?16:0;
#else
    return frames>=69?32:frames==9||frames==22?16:0;
#endif
}
static void CART_CALL box_stub(float x,float y,float w,float h,unsigned rgba){}
static void CART_CALL next_frame(void){
    unsigned deadline=++frames*433333;
    while(REG(0x10008028)-t0<deadline)feed();
}
static int CART_CALL start_stream(uint32_t rate,uint32_t channels){
    int rc=dl1_open(rate,channels);
    if(rc<0)return rc;
    DL1_REG(0x70)=(unsigned)received;
    DL1_REG(0x78)=(unsigned)received+sizeof received-1;
    DL1_REG(0x28)=(1u<<19)|(1u<<24);
    DL1_REG(0x14)=(DL1_REG(0x14)&~0x0300f000u)|(10u<<12);
    return rc;
}
static int CART_CALL push_stream(const void *data,uint32_t n){
    if(offered+n>131072)return -1;
    int was_running=dl1.started;
    int rc=dl1_write(data,n);
    if(rc>0){
        if(!was_running&&dl1.started)DL1_REG(0x10)|=64;
        const int16_t *s=data;
        for(int i=0;i<rc;i++)sent[offered++]=(uint16_t)s[2*i]|((unsigned)(uint16_t)s[2*i+1]<<16);
    }
    return rc;
}
static int test_tidepool(struct cart_engine2 *e){
    struct cart_level2 *a=&e->pgl.surface.base;
    a->v1.buttons=controls;a->v1.present=next_frame;a->v1.rect=box_stub;
    e->alloc=reserve_audio;e->release=release_audio;
#ifdef SPEAKER_TEST
    e->pgl.surface.base.v1.features&=~CART_AUDIO;
    ps101_cart_audio(e);
    if(!(e->pgl.surface.base.v1.features&CART_AUDIO))return -2;
    frames=0;dl1.played=0;
#else
    e->audio_open=start_stream;e->audio_write=push_stream;
#endif
    cart_entry entry=cart_select(fixture+384,(unsigned)fixture_end-(unsigned)fixture-640,a);
    if(!entry)return -1;
    unsigned cp,fp;
    __asm__ volatile("mrc p15,0,%0,c1,c0,2":"=r"(cp));
    __asm__ volatile("mcr p15,0,%0,c1,c0,2\nisb"::"r"(cp|0xf00000));
    __asm__ volatile("vmrs %0,fpexc":"=r"(fp));
    __asm__ volatile("vmsr fpexc,%0"::"r"(fp|(1u<<30)));
    t0=REG(0x10008028);
    int rc=entry(&a->v1);
    e->audio_close();
    __asm__ volatile("vmsr fpexc,%0"::"r"(fp));
    __asm__ volatile("mcr p15,0,%0,c1,c0,2\nisb"::"r"(cp));
#ifdef SPEAKER_TEST
    value(2,"FRAMES",frames);value(4,"DMA",dl1.played);value(6,"GAPS",dl1.gaps);
    return rc||frames!=165||dl1.played<250000||dl1.gaps||!speaker_ready();
#else
    unsigned best=0;int offset=0;
    for(int d=-512;d<=512;d++){
        unsigned match=0;
        for(int i=768;i<896;i++)match+=sent[i]==received[i+d];
        if(match>best){best=match;offset=d;}
    }
    unsigned errors=0,signal=0;
    for(unsigned i=512;i+4096<offered;i++){
        if(sent[i])signal++;
        if(sent[i]!=received[(int)i+offset])errors++;
        if(!(i&1023))feed();
    }
    value(2,"FRAMES",frames);value(3,"PCM",offered);value(4,"DMA",dl1.played);
    value(5,"SIGNAL",signal);value(6,"GAPS",dl1.gaps);
    value(7,"OFFSET",offset);value(8,"ERRORS",errors);
    return rc||errors||dl1.gaps||signal<12000||frames!=69;
#endif
}
