/* Pinstant dashboard WFI1 radio and local on-screen keyboard adapters. */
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
static int rsn_ok(const unsigned char *,unsigned);
static struct network { char name[33]; int dbm,secure; unsigned channel; } aps[32];
static unsigned total,survey_done;
static unsigned char beacon_time[8];
static void network_beacon(const unsigned char *data,unsigned n,unsigned channel,unsigned rcpi){
    if(n<38||rcpi>220||channel>14||!channel)return;
    char name[33];
    name[0]=0;
    int secure=0;
    for(unsigned i=36;i+2<=n;){
        unsigned id=data[i],len=data[i+1];
        i+=2;
        if(len>n-i)return;
        if(!id&&len&&len<=32){
            for(unsigned j=0;j<len;j++){
                unsigned c=data[i+j];
                if(c<32||c>=127)return;
                name[j]=c;
            }
            name[len]=0;
        }
        if(id==48)secure=rsn_ok(data+i,len);
        if(id==3&&len==1&&data[i]&&data[i]<=14)channel=data[i];
        i+=len;
    }
    if(!name[0])return;
    memcpy(beacon_time,data+24,8);
    unsigned i=0;
    int dbm=(int)(rcpi/2)-110;
    while(i<total && strcmp(aps[i].name,name))i++;
    if(i==32||(i<total && aps[i].dbm>=dbm))return;
    if(i==total)total++;
    while(i&&aps[i-1].dbm<dbm){aps[i]=aps[i-1];i--;}
    strcpy(aps[i].name,name);aps[i].dbm=dbm;aps[i].channel=channel;aps[i].secure=secure&&channel<=13;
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

#include "ui.h"
#include "ui_atlas.h"
#include "osk_core.h"
#include "../net/net.h"

void net_status(struct net_status *s){
    memset(s,0,sizeof *s);
    s->inited=1;s->link=online;s->has_ip=online&&last_ip;
    s->ip=last_ip;
}
char *net_ip_str(uint32_t ip,char *out){
    ip4_addr_t addr={ip};
    return ip4addr_ntoa_r(&addr,out,16);
}
int ps101_link(ui_net_link_t *link){
    memset(link,0,sizeof *link);
    link->wifi=1;
    if(online){
        memcpy(link->ssid,station_cfg.name,station_cfg.length);
        link->channel=sta.ch;
        link->rssi_dbm=(int)sta.rcpi/2-110;
    }
    return 0;
}

static struct osk_core keyboard;
static unsigned timing[10],sample;
static unsigned previous,repeat_time;
static unsigned buttons(void){
    feed();
    unsigned held=held_buttons(),edge=held&~previous,now=RADIO_TIME;
    if(edge)timing[sample++%8]=now;
    if(previous!=held)repeat_time=now+PS101_TICKS*2/5;
    else if((int)(now-repeat_time)>=0){
        edge|=held&15;
        repeat_time=now+PS101_TICKS/8;
    }
    previous=held;
    return edge;
}
static void show_keys(const char *name,const char *note){
    struct osk_core *k=&keyboard;
    char preview[80],label[24];
    int pos=0,first=k->cur>14?k->cur-14:0;
    while(first && ((unsigned char)k->text[first]&0xc0)==0x80)--first;
    if(first)preview[pos++]='<';
    for(int i=first;i<=k->len&&pos<76;){
        if(i==k->cur)preview[pos++]='|';
        if(i==k->len)break;
        int bytes;
        osk_utf8_dec(k->text+i,&bytes);
        if(k->show){memcpy(preview+pos,k->text+i,bytes);pos+=bytes;}
        else preview[pos++]='*';
        i+=bytes;
    }
    preview[pos]=0;
    ui_wifi_begin(name,"Start  Connect");
    ui_wifi_password(preview,note);
    wc_wipe(preview,sizeof preview);
    for(int i=0;i<k->g.nrows;i++)for(int j=0;j<k->g.r[i].n;j++){
        struct osk_key *key=&k->g.r[i].k[j];
        if(key->act==OSK_A_LEFT)strcpy(label,"<");
        else if(key->act==OSK_A_RIGHT)strcpy(label,">");
        else osk_key_label(k,key,label,sizeof label);
        ui_wifi_key(i,key->x,key->w,label,k->row==i&&k->col==j);
    }
    ui_wifi_end(UI_WIFI_KEYS);
}
static int keyboard_open(int kind,const char *name,const char *text,int limit){
    if(kind!=PIN_OSK_PASSWORD)return -1;
    previous=held_buttons();
    osk_core_open(&keyboard,kind,0,limit,name,text,0,0);
    debug_line("WIFI KEYBOARD");
    return 0;
}
static void keyboard_close(void){osk_core_wipe(&keyboard);}
static int keyboard_poll(int *type,char *out,int cap){
    static const int cmd[]={OSK_C_UP,OSK_C_DOWN,OSK_C_LEFT,OSK_C_RIGHT,OSK_C_PRESS,
        OSK_C_BKSP,OSK_C_SHIFT,OSK_C_DONE,OSK_C_CURL,OSK_C_CURR,OSK_C_SPACE};
    if(keyboard.dirty){show_keys(keyboard.title,"8-63 characters");keyboard.dirty=0;}
    unsigned edge=buttons();
    if(edge&(1u<<20))osk_core_cmd(&keyboard,OSK_C_CANCEL);
    else for(int i=0;i<11;i++)if(edge&(1u<<i)){osk_core_cmd(&keyboard,cmd[i]);break;}
    if(!keyboard.result)return 0;
    *type=keyboard.result;
    if(*type==PIN_OSK_EV_DONE)snprintf(out,cap,"%s",keyboard.text);
    else debug_line("WIFI CANCEL");
    keyboard_close();
    return 1;
}
static int station_status(struct pin_wifi_status *out){
    memset(out,0,sizeof *out);
    out->state=online?(!last_ip?PIN_WFI_JOINING:PIN_WFI_UP):PIN_WFI_IDLE;
    out->count=total;
    if(online){
        memcpy(out->ssid,station_cfg.name,station_cfg.length);
        out->rssi=(int)sta.rcpi/2-110;
        if(last_ip)net_ip_str(last_ip,out->address);
    }
    return 0;
}
static int station_scan(void){
    if(online)return -1;
    total=survey_done=0;
    memset(aps,0,sizeof aps);
    wifi_test();
    char msg[50];snprintf(msg,sizeof msg,"WIFI done=%u networks=%u",survey_done,total);
    debug_line(msg);
    return survey_done?0:-1;
}
static int station_get(uint32_t i,struct pin_wifi_ap *out){
    if(i>=total)return -1;
    memset(out,0,sizeof *out);
    strcpy(out->ssid,aps[i].name);
    out->rssi=aps[i].dbm;
    out->channel=aps[i].channel;
    out->security=aps[i].secure?PIN_WFI_PSK:PIN_WFI_UNSUPPORTED;
    return 0;
}
static int wfi_join(const char *name,const char *pass){
    if(online||!pass||strlen(pass)<8||strlen(pass)>63||!name||!name[0]||strlen(name)>32)return -1;
    wc_wipe(&station_cfg,sizeof station_cfg);
    station_cfg.length=strlen(name);
    memcpy(station_cfg.name,name,station_cfg.length);
    byte identity[44],digest[32];
    memcpy(identity,"PS101 MT6592",12);memcpy(identity+12,name,station_cfg.length);
    sha256(identity,12+station_cfg.length,digest);
    station_cfg.mac[0]=2;memcpy(station_cfg.mac+1,digest,5);
    feed();
    wc_pmk(pass,station_cfg.name,station_cfg.length,station_cfg.pmk);
    /* Mix input timings and the last AP timestamp under the PMK.
       Only USB provisioning installs a developer pairing token. */
    memcpy(timing+8,beacon_time,8);
    wc_prf(station_cfg.pmk,32,"PS101 local station",(byte*)timing,sizeof timing,
           station_cfg.entropy,sizeof station_cfg.entropy);
    feed();
    network_start();
    return online?0:-1;
}
static int station_leave(void){network_stop();return 0;}
void ps101_wifi_setup(void){
    static const struct pin_wifi_api api={
        PIN_WIFI_ABI,0,sizeof api,0,station_status,station_scan,station_get,wfi_join,station_leave
    };
    ui_wifi_bind(&api);
    ui_osk_open=keyboard_open;ui_osk_poll=keyboard_poll;ui_osk_close=keyboard_close;
    ui_net_link=ps101_link;
}
void ps101_wifi_sync(void){
    int active=ui_wifi_active();
    if(ps101_survey&&!active){
        keyboard_close();
        wc_wipe(timing,sizeof timing);
        memset(aps,0,sizeof aps);total=0;
        debug_line("WIFI CLOSED");
    }
    ps101_survey=active;
}
