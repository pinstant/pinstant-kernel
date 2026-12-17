// SPDX-License-Identifier: GPL-2.0-or-later
// Wire the same marketplace client as the Pi to the PC's single-threaded shell.
#include "network.h"
#include <stdio.h>
#include <string.h>
#include <pinstant/pin.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include "pinsys_int.h"
#include "pinshell_int.h"
#include "shell_licence.inc"

extern void pc_clock_setup(EFI_SYSTEM_TABLE *);
extern void pc_settings_setup(void);
extern const struct http_transport *ktls_transport(void);
extern const char *ktls_strerror(int);
extern volatile unsigned REPORT[128];
static unsigned store_flags;
static int server_ok;
int ps_in_job;

void pc_store_setup(EFI_SYSTEM_TABLE *table){
    pc_clock_setup(table);
    pc_settings_setup();
    pinsys_set_tls(ktls_transport(),ktls_strerror);
    pinsys_init(NULL);
    ps_store_init();
}
void ps_init(void){} // already initialized before the first dashboard frame
void pin_shell_poll(void){
    if(lan_busy())return;
    pinsys_poll();
    ps_work_poll();
    ps_store_poll();
    struct pin_store_info info;
    if(!pin_shell_store_info(0,&info)){
        // PCNET001 bits 3..5 advertise default Store support and state.
        // No address, credentials or search text appear in the status.
        unsigned n=info.n_results>0?(unsigned)info.n_results:0;
        store_flags=8|((unsigned)info.state<<4)|((n>65535?65535:n)<<16);
        if(info.state==PIN_STORE_OFFLINE)server_ok=0;
    }
}
unsigned pc_store_flags(void){return store_flags;}
int ps_card_ready(void){return REPORT[35]==2;}
int ps_net_online(void){
    const char *s=lan_status();
    return *s>='0'&&*s<='9';
}
void pin_shell_net(struct pin_shell_net_info *out){
    memset(out,0,sizeof *out);
    const char *s=lan_status();
    if(ps_net_online()){
        out->state=PIN_NET_ONLINE;
        snprintf(out->ip,sizeof out->ip,"%s",s);
        out->server_ok=server_ok;
    }else if(!strcmp(s,"Requesting address"))out->state=PIN_NET_CONNECTING;
    const char *url=pinsys_store_url(0),*scheme=strstr(url,"://");
    snprintf(out->server,sizeof out->server,"%s",scheme?scheme+3:url);
}
uint64_t psa_now_ms(void){return pin_time_us()/1000;}
uint64_t psa_now_us(void){return pin_time_us();}
void pin_logl(int level,const char *fmt,...){}
void psa_log(const char *fmt,...){}
void ps_set_server_ok(int ok){server_ok=ok;}
int ps_bridge_local(int s){return 0;}
int ps_app_title(const char *id,char *title,int n){return -1;}
void ps_apps_rescan(void){}
