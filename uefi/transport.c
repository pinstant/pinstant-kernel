// SPDX-License-Identifier: GPL-2.0-or-later
// Platform hooks for the kernel's verified TLS transport and nsock.
#include <efi.h>
#include <cpuid.h>
#include <string.h>
#include <stdlib.h>
#include "net.h"
#include "ktls.h"
#include "lwip/dns.h"
#include "clock.h"
#include <pinstant/pin.h>

static int64_t epoch;
static uint64_t epoch_us;
void pc_clock_setup(EFI_SYSTEM_TABLE *st){
    EFI_TIME t;
    if(EFI_ERROR(st->RuntimeServices->GetTime(&t,NULL)) ||
       t.Year<2020 || t.Year>9999 || t.Month<1 || t.Month>12 ||
       t.Day<1 || t.Day>31 || t.Hour>23 || t.Minute>59 || t.Second>59)return;
    epoch=clock_from_civil(t.Year,t.Month,t.Day,t.Hour,t.Minute,t.Second);
    if(t.TimeZone>=-1440&&t.TimeZone<=1440)epoch-=t.TimeZone*60;
    epoch_us=pin_time_us();
}
uint64_t ktls_plat_now_us(void){return pin_time_us();}
int ktls_plat_time(int64_t *s){
    // A custom Store's HTTP Date must never change TLS validation time.
    *s=epoch?epoch+(pin_time_us()-epoch_us)/1000000:0;
    return epoch?1:0;
}
void *ktls_plat_read_bundle(size_t *len){
    extern const uint8_t _binary_cacert_pem_start[],_binary_cacert_pem_end[];
    *len=(uintptr_t)_binary_cacert_pem_end-(uintptr_t)_binary_cacert_pem_start;
    void *data=malloc(*len);
    if(data)memcpy(data,_binary_cacert_pem_start,*len);
    return data;
}
int ktls_plat_random(void *buf,size_t n){
    unsigned a,b,c,d;
    if(!__get_cpuid(1,&a,&b,&c,&d)||!(c&bit_RDRND))return -1;
    uint8_t *p=buf;
    while(n){
        uint64_t word;
        unsigned char ok;
        for(int i=0;i<10;i++){
            __asm__ volatile("rdrand %0; setc %1":"=r"(word),"=qm"(ok)::"cc");
            if(ok)break;
        }
        if(!ok)return -1;
        size_t k=n<sizeof word?n:sizeof word;
        memcpy(p,&word,k);p+=k;n-=k;
    }
    return 0;
}

struct lookup { int used; net_resolve_cb cb; void *arg; };
static struct lookup pending[DNS_TABLE_SIZE];
static void resolved(const char *name,const ip_addr_t *ip,void *arg){
    struct lookup *r=arg;
    net_resolve_cb cb=r->cb;
    r->used=0;
    if(cb)cb(name,ip!=NULL,ip?ip4_addr_get_u32(ip_2_ip4(ip)):0,r->arg);
}
int net_resolve_async(const char *name,net_resolve_cb cb,void *arg){
    if(!name||!*name||strlen(name)>=DNS_MAX_NAME_LENGTH)return -1;
    for(unsigned i=0;i<DNS_TABLE_SIZE;i++){
        struct lookup *r=&pending[i];
        if(r->used)continue;
        *r=(struct lookup){1,cb,arg};
        ip_addr_t ip;
        err_t e=dns_gethostbyname(name,&ip,resolved,r);
        if(e==ERR_INPROGRESS)return 0;
        if(e==ERR_OK){resolved(name,&ip,r);return 0;}
        r->used=0;
        break;
    }
    return -1;
}
void net_resolve_cancel(net_resolve_cb cb,void *arg){
    // lwIP owns the slot until it calls resolved, even after cancellation.
    for(unsigned i=0;i<DNS_TABLE_SIZE;i++)
        if(pending[i].used&&pending[i].cb==cb&&pending[i].arg==arg)pending[i].cb=NULL;
}
