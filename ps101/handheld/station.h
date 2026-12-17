/* MT6592 station mode. The caller supplies a single chosen network.
 * Never use a partial SSID or downgrade to an open network. */
struct station_config {
    byte name[32],length,mac[6],reserved;
    byte pmk[32],entropy[32],token_hash[32];
};
static struct station_config station_cfg;
static struct {
    byte ap[6],ch,rcpi,dtim;
    unsigned interval,aid,cap,basic,serial;
} sta;
#define RADIO_TIME REG(0x10008028)
static unsigned le16(const byte *p){return p[0]+256u*p[1];}
static void set16(byte *p,unsigned n){p[0]=n;p[1]=n>>8;}
static const byte rsn[]={48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
static int rsn_ok(const byte *p,unsigned n){
    if(n<18 || memcmp(p,rsn+2,6))return 0;
    unsigned i=6;
    for(unsigned suite=0;suite<2;suite++){
        if(i+2>n)return 0;
        unsigned count=le16(p+i);i+=2;
        if(count>(n-i)/4)return 0;
        int ok=0;
        while(count--){if(!memcmp(p+i,rsn+(suite?16:10),4))ok=1;i+=4;}
        if(!ok)return 0;
    }
    return i+2>n || !(p[i]&64);
}
static void station_beacon(const byte *p,unsigned n,unsigned ch,unsigned rcpi){
    if(n<38||!rcpi||rcpi>220||rcpi<=sta.rcpi)return;
    int match=0,secure=0;
    unsigned dtim=1,basic=0;
    for(unsigned i=36;i+2<=n;){
        unsigned id=p[i],len=p[i+1];i+=2;
        if(len>n-i)return;
        if(!id&&len&&len==station_cfg.length&&!memcmp(p+i,station_cfg.name,len))match=1;
        if(id==48)secure=rsn_ok(p+i,len);
        if(id==3&&len==1)ch=p[i];
        if(id==5&&len>=2)dtim=p[i+1];
        if(id==1||id==50){
            static const byte speeds[]={2,4,11,22,44,66,12,18,24,36,48,72,96,108};
            for(unsigned j=i;j<i+len;j++)for(unsigned k=0;k<14;k++)
                if(p[j]==(128|speeds[k]))basic|=1u<<k;
        }
        i+=len;
    }
    if(!match||!ch||ch>13||!secure)return;
    memcpy(sta.ap,p+16,6);
    sta.ch=ch;sta.rcpi=rcpi;sta.dtim=dtim;sta.interval=le16(p+32);sta.cap=le16(p+34);
    sta.basic=basic?basic:15;
}
static void hif_command(unsigned id,const byte *data,unsigned len){
    unsigned words[32]={0};
    if(len>120)return;
    words[0]=0x50000008+len;
    words[1]=id|0x100|((++sta.serial&255)<<16);
    memcpy(words+2,data,len);
    send_hif(1,words,(len+11)&~3u);
}
static void set_bss(int connected){
    byte b[80]={0};
    b[1]=connected;b[3]=station_cfg.length;
    memcpy(b+4,station_cfg.name,b[3]);memcpy(b+36,sta.ap,6);
    set16(b+44,0x3fcf);set16(b+46,sta.basic);
    b[48]=0;b[51]=1;b[52]=7;b[53]=6;b[54]=3;
    memcpy(b+55,station_cfg.mac,6);
    b[65]=1;b[66]=sta.ch;b[77]=!!(sta.cap&32);b[78]=!!(sta.cap&1024);b[79]=0x72;
    hif_command(0x16,b,80);
}
static void set_station(unsigned state){
    byte b[40]={0};
    b[1]=0x41;memcpy(b+2,sta.ap,6);
    set16(b+8,sta.aid);b[10]=10;b[13]=3;
    set16(b+14,0x3fcf);set16(b+16,sta.basic);b[20]=state;
    b[33]=sta.rcpi;b[34]=state==2;
    hif_command(0x17,b,40);
}
static void send_mgmt(int assoc){
    unsigned words[48]={0};
    byte *h=(byte*)words,*p=h+16;
    h[2]=20;h[3]=0xd0;h[4]=24;h[5]=128;h[12]=++sta.serial;h[13]=5;
    p[0]=assoc?0:0xb0;
    memcpy(p+4,sta.ap,6);memcpy(p+10,station_cfg.mac,6);memcpy(p+16,sta.ap,6);
    unsigned n=30;
    if(!assoc)p[26]=1;
    else {
        const byte rates[]={1,8,130,132,139,150,12,18,24,36,50,4,48,72,96,108};
        set16(p+24,0x11|(sta.cap&0x420));p[26]=10;
        p[29]=station_cfg.length;memcpy(p+n,station_cfg.name,p[29]);n+=p[29];
        memcpy(p+n,rates,sizeof rates);n+=sizeof rates;
        memcpy(p+n,rsn,sizeof rsn);n+=sizeof rsn;
    }
    set16(h,n+16);
    send_hif(1,words,(n+19)&~3u);
}
static unsigned rx_data[1024];
static int receive_wifi(void){
    unsigned lengths=REG(HIF(0x50));
    if(!lengths)return 0;
    unsigned port=!(lengths&65535);
    unsigned n=port?lengths>>16:lengths&65535;
    if(n>4092||n<4)return -1;
    read_hif(port,rx_data,((n+3)&~3u)+4);
    return (rx_data[0]&65535)==n?(int)n:0;
}
static int station_join(void){
    if(!sta.ch){line(2,"NO WPA2 MATCH");return 0;}
    value(3,"CHANNEL",sta.ch);
    sta.serial=3;
    byte config[12]={0};memcpy(config,station_cfg.mac,6);
    hif_command(0xc1,config,12);
    byte active[4]={0,1};hif_command(0x15,active,4);
    byte filter[4]={11};hif_command(0x0b,filter,4);
    byte ch[20]={0,1,0,sta.ch,0,1,0,0};
    set16(ch+8,8000);memcpy(ch+12,sta.ap,6);
    hif_command(0x20,ch,20);
    int step=0;
    unsigned t=RADIO_TIME;
    while(RADIO_TIME-t<52000000){
        feed();
        int len=receive_wifi();
        if(len<0)return 0;
        if(len<12)continue;
        unsigned n=len,type=(rx_data[0]>>16)&3;
        byte *p=(void*)rx_data;
        if(type==1){
            if(p[4]==0x18&&!step&&n>=20&&p[9]==1&&!p[10]&&p[11]==sta.ch){
                line(3,"CHANNEL READY");
                set_station(0);send_mgmt(0);step=1;
            }else if(p[4]==0x17)value(4,"TX STATUS",p[9]);
            else value(5,"EVENT",p[4]);
        }else if(type==3){
            unsigned off=12+(p[4]&3);
            if(n<off+26)continue;
            p+=off;
            if(memcmp(p+4,station_cfg.mac,6)||memcmp(p+10,sta.ap,6))continue;
            if(p[0]==0xb0&&step==1&&n>=off+30&&le16(p+24)==0&&le16(p+26)==2){
                value(4,"AUTH STATUS",le16(p+28));if(le16(p+28))return 0;
                send_mgmt(1);step=2;
            }else if(p[0]==0x10&&step==2&&n>=off+30){
                value(4,"ASSOC STATUS",le16(p+26));if(le16(p+26))return 0;
                sta.aid=le16(p+28)&0x3fff;
                set_bss(1);set_station(2);
                byte pm[12]={0,sta.dtim};set16(pm+2,sta.aid);set16(pm+4,sta.interval);
                hif_command(0x1a,pm,12);
                ch[2]=1;hif_command(0x20,ch,20);
                return 1;
            }
        }
    }
    value(4,"JOIN TIMEOUT",step);
    return 0;
}
#include "sta-wpa.h"
static void station_connect(void){
    if(!station_join())return;
    start_security();
    unsigned t=RADIO_TIME;
    while(RADIO_TIME-t<65000000){
        feed();
        int n=receive_wifi();
        if(n<16)continue;
        byte *p=(void*)rx_data;
        if((p[2]&3)==0){
            unsigned off=12+(p[4]&3);
            if(n>=off+14)receive_ethernet(p+off,n-off);
            if(authorised)break;
        }
    }
    if(!authorised)line(4,"WPA NOT READY");
#ifdef WIFI_UI
    if(authorised)return;
#endif
    end_security();
}
