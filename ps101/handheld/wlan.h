/* WLAN function 3. Enable the MT6323's shared 3V3 supply only from
 * the measured idle state and restore the selector after shutdown. */
#define HIF(off) (0x180f0000u+(off))
static int pmic_write(unsigned a,unsigned v){
    if(!wait_state(0))return 0;
    wr(0x1000d09c,0x80000000u|(a<<15)|v);
    return wait_state(0);
}
static int calibrate(void){
    unsigned a,b;
    if(!read16(0x416,&a)||a!=0x1c||!read16(0x418,&b)||b)return 0;
    const byte cmd[]={1,20,1,0,1};
    int ok=pmic_write(0x416,0x10)&&read16(0x416,&a)&&a==0x10&&
        set_bit(0x416,128)&&set_bit(0x416,32)&&set_bit(0x418,4096)&&
        set_bit(0x418,16384);
    if(ok)ok=wmt(cmd,5,630);
    pmic_write(0x416,0x10);
    pmic_write(0x418,0);
    delay(100000);
    if(!read16(0x418,&b)||!read16(0x416,&a))return 0;
    value(4,"CAL RESULT",ok);value(5,"CAL VCN",a<<16|b);value(6,"CAL EVENT",reply[5]);
    if(b||a!=0x10)return 0;
    return pmic_write(0x416,0x1c)&&ok;
}
static unsigned wifi_crc(const byte *p,unsigned n){
    unsigned crc=~0u;
    while(n--){
        crc^=*p++;
        for(unsigned i=0;i<8;i++)crc=(crc>>1)^((0u-(crc&1))&0xedb88320u);
    }
    return ~crc;
}
static void send_hif(unsigned port,const unsigned *data,unsigned size){
    (void)REG(HIF(0x14));
    wr(HIF(0x58),(port<<20)|size);
    for(unsigned i=0;i<size/4;i++)REG(HIF(0x28+4*port))=data[i];
    __asm__ volatile("dsb sy":::"memory");
}
static void read_hif(unsigned port,unsigned *buf,unsigned size){
    (void)REG(HIF(0x14));
    wr(HIF(0x58),((2+port)<<20)|size);
    for(unsigned i=0;i<size/4;i++)buf[i]=REG(HIF(0x30+4*port));
}
#ifdef PS101_STATION
#include "station.h"
#endif
/* Passive 2.4 GHz survey. Do not log SSIDs, addresses or payloads. */
static void passive_scan(void){
    unsigned buf[1024],seen=0,beacons=0,events=0,channels=0,done=0;
    byte *p=(void*)buf;
    (void)REG(HIF(0x10));(void)REG(HIF(0x20));(void)REG(HIF(0x24));
    unsigned t=REG(0x10008028);
    buf[0]=0x50000008;buf[1]=0x10080;
    send_hif(1,buf,8);
    unsigned scanned=0;
    for(unsigned k=0;k<10000000 && REG(0x10008028)-t<78000000;k++){
        if(!(k&4095))feed();
        unsigned lengths=REG(HIF(0x50));
        if(!lengths)continue;
        unsigned port=!(lengths&65535);
        unsigned n=port?lengths>>16:lengths&65535;
        if(n>4092||n<4){value(4,"SIZE",n);break;}
        read_hif(port,buf,((n+3)&~3u)+4);
        seen++;
        unsigned type=(buf[0]>>16)&3;
        if(type==1&&n>=8){
            events++;
            if(p[4]==2&&p[5]==1&&n>=16&&!scanned){
                value(5,"NIC VERSION",buf[2]);
                memset(buf,0,120);
                buf[0]=0x50000078;buf[1]=0x2011e;
                p[8]=1;p[11]=1;p[50]=1;
                send_hif(1,buf,120);
                scanned=1;
            }else if(p[4]==0x15&&n>=12&&p[8]==1){
                done=1;break;
            }else if(events<6)value(5,"EVENT",p[4]);
        }else if(type==3&&n>=52){
            unsigned off=12+(p[4]&3);
            if((p[off]&0xfc)==128){
                beacons++;
#ifdef WIFI_UI
                network_beacon(p+off,n-off,p[10],p[9]);
#endif
#ifdef PS101_STATION
                station_beacon(p+off,n-off,p[10],p[9]);
#endif
                if(p[10]>0&&p[10]<=14)channels|=1u<<p[10];
            }
        }
    }
    value(4,"PACKETS",seen);value(5,"EVENTS",events);
    value(6,"BEACONS",beacons);value(7,"CHANNELS",channels);
    line(3,done?"SCAN DONE":"SCAN TIMEOUT");
#ifdef WIFI_UI
    survey_done=done;
#endif
}
static int wifi_download(unsigned fw){
    unsigned buf[518],serial=0;
    if(REG(fw)!=0x574b544d||REG(fw+8)!=4||
       wifi_crc((void*)(fw+8),0x403a0-8)!=REG(fw+4))return 0;
    for(unsigned j=0;j<4;j++){
        unsigned off=REG(fw+16+16*j),n=REG(fw+24+16*j),addr=REG(fw+28+16*j);
        if(off>=0x403a0||n>0x403a0-off||(n&3))return 0;
        for(unsigned i=0;i<n;){
            feed();
            unsigned len=n-i>2048?2048:n-i;
            buf[0]=len+24;buf[1]=1|((++serial&255)<<8);
            buf[2]=addr+i;buf[3]=len;
            buf[4]=wifi_crc((void*)(fw+off+i),len);
            buf[5]=0x80000001;
            memcpy(buf+6,(void*)(fw+off+i),len);
            send_hif(0,buf,len+24);
            unsigned got=0;
            for(unsigned k=0;k<500000;k++){
                got=REG(HIF(0x50));
                if(got&65535)break;
            }
            if((got&65535)!=8){
                value(6,"PACKET",serial);value(7,"RX SIZE",got);
                value(4,"IRQ",REG(HIF(0x10)));return 0;
            }
            read_hif(0,buf,8);
            if(buf[0]!=(0x10008|(serial<<24))||(buf[1]&255)){
                value(5,"SEQ",serial);value(6,"RX",buf[0]);value(7,"STATUS",buf[1]);return 0;
            }
            (void)REG(HIF(0x20));
            i+=len;
        }
        value(3,"FW OK",j);
    }
    value(3,"EMI WLAN",REG(0x82420000));
    value(4,"EMI WMT",REG(0x824e0000));
    buf[0]=16;buf[1]=2|((++serial&255)<<8);buf[2]=1;buf[3]=REG(fw+28);
    send_hif(0,buf,16);
#ifndef WIFI_UI
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
#endif
    unsigned t0=REG(0x10008028);
    for(unsigned k=0;k<50000 && REG(0x10008028)-t0<65000000;k++){
        if(REG(HIF(0))&(1<<21))return 1;
        feed();delay(1000);
    }
    value(5,"WCIR AFTER",REG(HIF(0)));
    value(6,"TICKS",REG(0x10008028)-t0);
    value(6,"RX AFTER",REG(HIF(0x50)));
    value(7,"IRQ AFTER",REG(HIF(0x10)));
    value(4,"MAIL0",REG(HIF(0x40)));
    value(4,"MAIL1",REG(HIF(0x44)));
    value(3,"PC",REG(0x18070160));delay(1000);
    value(3,"PC",REG(0x18070160));delay(1000);
    value(3,"PC",REG(0x18070160));
    return 0;
}
static void wlan_off(void){
    byte func[]={1,6,2,0,3,0};
    unsigned x;
    if(wmt(func,6,5))line(4,"WLAN OFF");
    pmic_write(0x418,0);
    delay(200000);
    if(read16(0x418,&x)&&!x)pmic_write(0x416,0x1c);
    if(read16(0x416,&x))value(5,"END BT",x);
    if(read16(0x418,&x))value(6,"END WLAN",x);
}
static void wlan_rom(void){
    unsigned fw=0x82100000,entries=REG(fw+8);
    value(4,"SECTIONS",entries);
    for(unsigned j=0;j<entries&&j<5;j++){
        value(1,"OFFSET",REG(fw+16+j*16));
        value(2,"LENGTH",REG(fw+24+j*16));
        value(3,"DEST",REG(fw+28+j*16));
    }
    unsigned bt,wlan;
    if(!read16(0x416,&bt)||bt!=0x1c||!read16(0x418,&wlan)||wlan)return;
    byte func[]={1,6,2,0,3,1};
    if(!wmt(func,6,5))return;
    line(4,"WLAN ON");
    unsigned x;
    if(pmic_write(0x416,0x10)&&read16(0x416,&x)&&x==0x10&&
       set_bit(0x418,4096)&&set_bit(0x418,16384)){
        delay(500000);
        unsigned chip=REG(HIF(0));
        value(5,"WCIR",chip);
        wr(HIF(4),0x202);
        if(wait_ack(HIF(4),0x100,0x100)){
            value(6,"OWN",REG(HIF(4)));
            value(7,"RX",REG(HIF(0x50)));
            if((chip&65535)==0x6592&&wifi_download(fw)){
                value(5,"WIFI READY",REG(HIF(0)));
                passive_scan();
#ifdef PS101_STATION
                if(station_cfg.length)station_connect();
                if(authorised)return;
#endif
            }
        }
    }
    wlan_off();
}
