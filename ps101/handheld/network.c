/* Pinstant dashboard Wi-Fi discovery and USB-provisioned station mode. */
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "draw.h"
#include "fb.h"
#include "profile.h"
extern void input_frame(unsigned);
extern unsigned held_buttons(void);
extern void debug_line(const char *);
extern void pgl_soft_present(const uint32_t *,int,int);
int ps101_survey;
static unsigned canvas[640*360];
static struct network { char name[33]; int dbm; unsigned channel; } aps[32];
static unsigned total,survey_done;
static void network_beacon(const unsigned char *data,unsigned n,unsigned channel,unsigned rcpi){
    if(n<38||rcpi>220||channel>14||!channel)return;
    char name[33];
    name[0]=0;
    for(unsigned i=36;i+2<=n;){
        unsigned id=data[i],len=data[i+1];
        i+=2;
        if(len>n-i)return;
        if(!id&&len&&len<=32){
            for(unsigned j=0;j<len;j++){
                unsigned c=data[i+j];
                name[j]=c>=32&&c<127?c:'?';
            }
            name[len]=0;
        }
        if(id==3&&len==1&&data[i]&&data[i]<=14)channel=data[i];
        i+=len;
    }
    if(!name[0])return;
    unsigned i=0;
    int dbm=(int)(rcpi/2)-110;
    while(i<total && strcmp(aps[i].name,name))i++;
    if(i==32||(i<total && aps[i].dbm>=dbm))return;
    if(i==total)total++;
    while(i&&aps[i-1].dbm<dbm){aps[i]=aps[i-1];i--;}
    strcpy(aps[i].name,name);aps[i].dbm=dbm;aps[i].channel=channel;
}
static void note(int row,const char *s){
    (void)row;
    debug_line(s);
}
static void metric(int row,const char *s,unsigned v){
    (void)row;
    if(!strcmp(s,"BEACONS")||!strcmp(s,"FINAL POWER")||!strcmp(s,"WIFI READY")||
       !strcmp(s,"STP HDR")||!strcmp(s,"IRQ ERR")||!strcmp(s,"CAL RESULT")){
        char msg[52];snprintf(msg,sizeof msg,"%s %x",s,v);debug_line(msg);
    }
}
static void wait_radio(unsigned loops){
    unsigned start=REG(0x10008028);
    /* In U01 the CPU runs uncached. Give the ROM time to start here too. */
    unsigned ticks=loops>=4000000?260000:loops>=2000000?520000:loops>=100000?13000:130;
    for(unsigned i=0;i<3000000 && REG(0x10008028)-start<ticks;i++){}
}
#define PS101_STATION
#define WIFI_UI
#define CONN_TEST
#define WMT_PATCH_TEST
#define WLAN_TEST
#define value metric
#define line note
#define delay wait_radio
#include "wifi.h"
#undef delay
#undef line
#undef value
#include "lan.h"
static void panel(unsigned first,int loading){
    unsigned char *old=fb;
    unsigned h=height;
    fb=(unsigned char *)canvas;height=360;
    fillRect(0,0,640,360,0x101727);
    drawStringAA("Wi-Fi",28,19,0xf5faFF,4);
    drawStringAA("2.4 GHz    /    WPA2",379,28,0x64e8c6,2);
    if(loading)drawStringAA("Scanning for nearby networks...",30,147,0xd7e0ef,3);
    else if(!total)drawStringAA(survey_done?"No networks found":"Scan failed. Press A to retry.",30,147,0xd7e0ef,3);
    else for(unsigned j=0;j<6&&j+first<total;j++){
        struct network *a=&aps[j+first];
        int y=70+j*38;
        fillRoundRect(22,y,596,34,7,0x1c2940);
        char name[33];strcpy(name,a->name);
        for(int k=strlen(name);k>0&&textWidthAA(name,2)>362;k--)name[k-1]=0;
        drawStringAA(name,36,y+8,0xf3f7fb,2);
        char info[40];snprintf(info,sizeof info,"Ch %u",a->channel);
        drawStringAA(info,414,y+8,0xc7d5ea,2);
        snprintf(info,sizeof info,"%d dBm",a->dbm);
        drawStringAA(info,495,y+8,0x64e8c6,2);
    }
    if(!loading)drawStringAA(total>6?"Up / Down   Page      A   Rescan      B   Back":"A   Rescan      B   Back",28,319,0xb8c8de,2);
    fb=old;height=h;
    pgl_soft_present(canvas,640,360);
}
int ps101_network(void){
    ps101_survey=1;
    unsigned last=~0u,first=0;
    if(online){
        connected_panel();
        ps101_survey=0;
        return 0;
    }
    for(int refresh=1;;){
        if(refresh){
            panel(0,1);
            first=total=survey_done=0;
            memset(aps,0,sizeof aps);
            wifi_test();
            char msg[50];snprintf(msg,sizeof msg,"WIFI done=%u networks=%u",survey_done,total);
            debug_line(msg);
            panel(0,0);refresh=0;
        }
        feed();input_frame(0);
        unsigned mask=held_buttons(),edge=mask&~last;
        last=mask;
        if(edge&32)break;
        if(edge&16)refresh=1;
        if((edge&1)&&first){first-=6;panel(first,0);}
        if((edge&2)&&first+6<total){first+=6;panel(first,0);}
    }
    memset(aps,0,sizeof aps);memset(canvas,0,sizeof canvas);
    while(held_buttons()&32){input_frame(0);feed();}
    ps101_survey=0;
    return 0;
}
