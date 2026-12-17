/* SPDX-License-Identifier: GPL-2.0-or-later
 * U01 session. Optional DMA tests restore digital registers. GPIO114
 * is a reference-board candidate, not a confirmed PS101 amplifier pin. */
#include "pmic.h"
#ifdef AUDIO_STREAM_TEST
#include "dl1.h"
#include "cart_audio.h"
#ifdef TIDEPOOL_TEST
#include "audio-cart.h"
#else
static int16_t samples[256];
static volatile unsigned loopback[4096] __attribute__((aligned(128)));
static struct cart_mixer stream;
#endif
static uint32_t CART_CALL clock_us(void){return REG(0x10008028)/13;}
static struct cart_engine2 host={
    .pgl.surface.base.v1={sizeof host,1,5,CART_CORE2|CART_AUDIO},
    .clock_us=clock_us,.audio_open=dl1_open,.audio_write=dl1_write,.audio_close=dl1_close
};
static void stream_test(void){
    if(DL1_REG(0x10)||DL1_REG(0x20)||DL1_REG(0x24)||DL1_REG(0x28)||
       DL1_REG(0x2c)||DL1_REG(0x30)||(DL1_REG(0x6c)&0x60)||
       (DL1_REG(0x124)&1)||(DL1_REG(0x34)&1)){line(2,"BUSY");return;}
    unsigned ctrl=REG(0x10008020),clk=REG(0x10008024);
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    unsigned awb=DL1_REG(0x70),end=DL1_REG(0x78);
#ifdef TIDEPOOL_TEST
    int rc=test_tidepool(&host);
#ifdef SPEAKER_TEST
    if(!rc)rc=test_tidepool(&host);
#endif
    DL1_REG(0x28)=0;DL1_REG(0x70)=awb;DL1_REG(0x78)=end;
#else
    int rc=cart_audio_open(&stream,&host.pgl.surface.base.v1);
    if(rc)goto done;
    for(int i=0;i<256;i++)samples[i]=i*4-512;
    cart_audio_play(&stream,0,samples,256,256,128,1);
    DL1_REG(0x70)=(unsigned)loopback;
    DL1_REG(0x78)=(unsigned)loopback+sizeof loopback-1;
    DL1_REG(0x28)=(1u<<19)|(1u<<24);
    DL1_REG(0x14)=(DL1_REG(0x14)&~0x0300f000u)|(10u<<12);
    unsigned t=clock_us(),submitted=0;
    for(int i=0;i<61;i++){
        unsigned deadline=i*33333;
        while(clock_us()-t<deadline)feed();
        int n=cart_audio_pump(&stream);
        if(n<0){rc=n;break;}
        if(!i)DL1_REG(0x10)|=64;
        submitted+=n;
    }
    cart_audio_close(&stream);
    DL1_REG(0x28)=0;DL1_REG(0x70)=awb;DL1_REG(0x78)=end;
    unsigned matches=0;
    for(int i=1;i<4096;i++){
        int prev=(int16_t)loopback[i-1],v=(int16_t)loopback[i];
        if(v==(prev==508?-512:prev+4)&&v==2*(int16_t)(loopback[i]>>16))matches++;
    }
    value(5,"SUBMITTED",submitted);value(6,"PLAYED",dl1.played);value(7,"GAPS",dl1.gaps);
    value(8,"MATCH",matches);
    if(matches<4094||dl1.gaps||dl1.played<95500||dl1.played>96500)rc=-1;
done:
#endif
    REG(0x10008020)=0;REG(0x10008024)=clk;REG(0x10008020)=ctrl;
    value(9,"RESULT",rc);
}
#endif
void run(void){
    display(0,"PINSTANT AUDIO / A01");
    unsigned cid;
    if(!read16(0x100,&cid)||cid!=0x2023){line(1,"UNKNOWN PMIC");return;}
    value(1,"CID",cid);
    static const unsigned regs[]={0x102,0x108,0x10e,0x52,0x5e,0x64,0x700,0x702,0x704,
        0x706,0x708,0x70a,0x70c,0x70e,0x710,0x712};
    for(unsigned i=0;i<sizeof regs/sizeof *regs;i++){
        unsigned v;
        if(!read16(regs[i],&v)){line(2,"PMIC READ FAILED");return;}
        value(i+2,"REG / DATA",(regs[i]<<16)|v);
        feed();
    }
    unsigned infra=REG(0x10001048);
    value(18,"INFRA PDN",infra);
    value(19,"GPIO114 MODE",(REG(0x10005760)>>12)&7);
    value(20,"GPIO114 DIR OUT",((REG(0x10005070)&4)<<2)|((REG(0x10005470)>>2)&1));
    if(!(infra&32)){
        unsigned top=REG(0x11220000);
        value(21,"AUDIO TOP",top);
        if(!(top&4))value(22,"AFE DAC",REG(0x11220010));
#ifdef AUDIO_STREAM_TEST
        if(!(top&4))stream_test();
#endif
    }
}
