/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "speaker.h"
void run(void){
    display(0,"PINSTANT / 5S MELODY");
    if(!speaker_ready()||dl1_open(48000,2)<0){line(1,"UNEXPECTED STATE");return;}
    unsigned ctrl=REG(0x10008020),clk=REG(0x10008024);
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    route_on();
    DL1_REG(0x10)=3;
    pause_ms(5);
    unsigned count=0,err=0;
    static unsigned mon[5],diff[5];
    unsigned amp=0,rate=0,clocks=0,cur=0;
    int codec=codec_on();
    if(codec&&amp_on()){
        for(unsigned j=0;j<5;j++)read16(0x4016+2*j,&mon[j]);
        read16(0x52,&amp);read16(0x4002,&rate);read16(0x108,&clocks);
        cur=DL1_REG(0x44);
        /* Fill only the half DMA has vacated. Three halves per note,
         * 20 notes = 5.12 seconds at 48 kHz. Last two halves drain. */
        static const unsigned hz[]={523,659,784,1047,880,784,659,587,523,392};
        unsigned start=REG(0x10008028),last=cur-(unsigned)dl1_ring,phase=0;
        while(count<62 && REG(0x10008028)-start<78000000){
            feed();
            pause_ms(2);
            if(!healthy()){err=1;break;}
            unsigned pos=DL1_REG(0x44)-(unsigned)dl1_ring;
            if(pos>=sizeof dl1_ring){err=2;break;}
            if(!((pos^last)&16384))continue;
            unsigned first=(last&16384)>>2;
            last=pos;
            unsigned step=(hz[(count/3)%10]*65536u+24000)/48000;
            for(unsigned i=0;i<4096;i++){
                int t=(count%3)*4096+i;
                int level=t<512?t:t>=11776?12287-t:512;
                int x=(phase>>9)&127;
                unsigned v=count>=60?0:(uint16_t)(((x<64?x:127-x)-32)*level/16);
                dl1_ring[first+i]=v|(v<<16);
                phase+=step;
            }
            dl1_clean(first,4096);
            for(unsigned j=0;j<5;j++){
                unsigned v;
                if(read16(0x4016+2*j,&v))diff[j]|=v^mon[j];
            }
            count++;
        }
        if(count<62&&!err)err=3;
    }else err=1;
    cur=DL1_REG(0x44)-cur;
    unsigned status=0;read16(0x5e,&status);
    for(unsigned i=0;i<8192;i++)dl1_ring[i]=0;
    dl1_clean(0,8192);
    if(codec)amp_off();
    codec_off();route_off();dl1_close();
    for(unsigned j=0;j<5;j++)value(11+j,"MON DIFF",(mon[j]<<16)|diff[j]);
    value(5,"AMP",amp);value(8,"RATE",rate);value(9,"CLOCKS",clocks);value(10,"DMA DELTA",cur);
    value(6,"CODEC",codec);value(7,"TRIM",trim);
    REG(0x10008020)=0;REG(0x10008024)=clk;REG(0x10008020)=ctrl;
    value(1,"HALVES",count);value(2,"STATUS",status);value(3,"ERROR",err);
    line(4,ready_state()?"RESTORED":"CHECK POWER STATE");
}
