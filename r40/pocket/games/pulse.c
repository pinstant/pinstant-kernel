// Pulse — a timing game for the R40 SDK subset.
#include <pinstant/pin.h>
#include "gfx.h"
#include <stdio.h>
#define PAPER HEX(0xf8f6ff)
#define VIOLET HEX(0xb8a4ff)
#define MINT HEX(0x59e9be)
#define CORAL HEX(0xff728c)
static void text(int x,int y,int size,unsigned c,const char *s){
    gfx_text(FONT_UI,x,y,size,c,ALIGN_CENTER,s);
}
static unsigned distance(int a,int b){return a<b?b-a:a-b;}
int pin_main(int argc,char **argv){
    int hit=0,best=0,paused=0,miss=0,perfect=0;
    unsigned t=0,start=pin_time_us(),feedback=0;
    gfx_init();
    while(!pin_quit_requested()){
        pin_input_update();
        unsigned now=pin_time_us(),dt=now-start;start=now;
        if(dt>125000)dt=125000;
        if(pin_pad_pressed(0,PIN_PAD_START))paused=!paused;
        int difficulty=hit<16?hit:16;
        int target=960+(hit?((hit*391)%1000)-500:0);
        int radius=160-difficulty*7;
        if(!paused)t+=dt;
        int period=1850000-difficulty*59000;
        int phase=(t%period)*1000u/period;
        int x=240+(phase>500?1000-phase:phase)*1440/500;
        if(!paused&&pin_pad_pressed(0,PIN_PAD_A)){
            unsigned d=distance(x,target);
            miss=d>radius;perfect=d<=24;
            hit=miss?0:hit+1;if(hit>best)best=hit;
            feedback=340000;
        }
        unsigned accent=feedback&&miss?CORAL:MINT;
        char b[48];
        gfx_begin(HEX(0x100f1e));
        gfx_vgrad(0,0,1920,1080,HEX(0x121022),HEX(0x221636));
        gfx_text(FONT_BIG,144,167,78,PAPER,ALIGN_LEFT,"PULSE");
        snprintf(b,sizeof b,"BEST   %d",best);
        gfx_text(FONT_UI,1776,160,44,VIOLET,ALIGN_RIGHT,b);
        snprintf(b,sizeof b,"%d",hit);
        gfx_text(FONT_BIG,960,410,184,PAPER,ALIGN_CENTER,b);
        gfx_rrect(174,499,1572,180,90,HEX(0x392b53));
        gfx_rrect(240,585,1440,8,4,HEX(0x7e669f));
        gfx_glow(target,589,245,col_alpha(accent,0.28f));
        gfx_rrect(target-radius,510,radius*2,158,40,accent);
        gfx_rect(target-3,515,6,148,HEX(0x245f58));
        gfx_glow(x,589,123,col_alpha(PAPER,0.55f));
        gfx_disc(x,589,38,HEX(0x180d25));gfx_disc(x,589,29,PAPER);
        text(960,820,60,accent,paused?"Paused":feedback?(miss?"Miss":perfect?"Perfect":"Hit"):"Press A inside the mint zone");
        text(960,973,35,VIOLET,"Start   Pause      /      L1 + R1   Dashboard");
        gfx_end();
        if(!paused)feedback=feedback>dt?feedback-dt:0;
    }
    gfx_shutdown();
    return 0;
}
