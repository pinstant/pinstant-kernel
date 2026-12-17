#include "board.h"
#include <string.h>
void __aeabi_memclr8(void *p,unsigned n){memset(p,0,n);}
void __aeabi_memclr(void *p,unsigned n){memset(p,0,n);}
size_t strlen(const char *s){const char *p=s;while(*p)p++;return p-s;}
void *memmove(void *d,const void *s,size_t n){
    if((uintptr_t)d<=(uintptr_t)s)return memcpy(d,s,n);
    while(n){--n;((char *)d)[n]=((const char *)s)[n];}
    return d;
}
void __aeabi_memclr4(void *p,unsigned n){memset(p,0,n);}
void __aeabi_memcpy(void *p,const void *q,unsigned n){memcpy(p,q,n);}
#define CONN_TEST
#define WMT_PATCH_TEST
#define WLAN_TEST
#define PS101_STATION
#include "wifi.h"
void run(unsigned platform,unsigned crc,unsigned size){
    if(size!=0x40000+sizeof station_cfg)return;
    memcpy(&station_cfg,(void*)0x81040000,sizeof station_cfg);
    memset((void*)0x81040000,0,sizeof station_cfg);
    if(!station_cfg.length||station_cfg.length>32)return;
    display(0,"PS101 / WIFI");
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    wifi_test();
    memset(&station_cfg,0,sizeof station_cfg);
}
