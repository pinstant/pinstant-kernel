/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <pinstant/pin.h>
#include <pinstant/pin_engine.h>
#include <pinstant/pin_save.h>
#include <string.h>
#include <stdlib.h>
#include "shelf.h"
#include "graphics.h"
#include "full.h"
static struct pin_fb fb;
static unsigned shown,last;
static int quit;
extern int cart_run(uint8_t *,unsigned,const char *,unsigned);
void cart_sync(uint8_t *p,unsigned n){pin_abi()->mem_icache_sync(p,n);}
unsigned cart_clock_us(void){return (unsigned)pin_time_us();}
unsigned cart_keys(void){
    pin_input_update();
    if(quit||pin_quit_requested())return 32;
    static const int keys[]={PIN_KEY_UP,PIN_KEY_DOWN,PIN_KEY_LEFT,PIN_KEY_RIGHT,PIN_KEY_ENTER,PIN_KEY_ESCAPE};
    static const int pad[]={PIN_PAD_UP,PIN_PAD_DOWN,PIN_PAD_LEFT,PIN_PAD_RIGHT,PIN_PAD_A,PIN_PAD_B};
    unsigned k=0;
    for(int i=0;i<6;i++)if(pin_key_down(keys[i])||pin_pad_down(0,pad[i]))k|=1u<<i;
    if(pin_key_down(PIN_KEY_SPACE))k|=16;
    return k;
}
void cart_display(const unsigned *pixels){
    if(++shown==1||shown%150==0){
        unsigned hash=2166136261u;
        for(int j=0;j<320*240;j++)hash=(hash^pixels[j])*16777619u;
        pin_log("PCART %s frame %u hash %08x center %08x corner %08x\n",
                graphics_status(),shown,hash,pixels[120*320+160],pixels[0]);
    }
    unsigned dt=cart_clock_us()-last;
    if(dt<33000)pin_sleep_us(33000-dt);
    last=cart_clock_us();
    for(int y=0;y<240;y++)memcpy(fb.pixels+y*fb.pitch,pixels+y*320,1280);
    pin_fb_present(&fb);
}
void cart_fault(void){quit=1;}
static int save_read(const char *name,void *p,uint32_t n){return (int)pin_save_read(name,p,n);}
static int save_write(const char *name,const void *p,uint32_t n){return pin_save_write(name,p,n);}
static int open_audio(uint32_t rate,uint32_t channels){
    struct pin_audio_config cfg={rate,channels,PIN_AUDIO_S16,4096};
    int rc=pin_abi()->audio_open(&cfg);
    return rc<0?rc:(int)cfg.rate;
}
#ifdef PIN_CART_UDP
static int send_udp(int h,uint32_t ip,uint16_t port,const void *p,uint32_t n){
    return (int)pin_abi()->net_udp_sendto(h,ip,port,p,n);
}
static int recv_udp(int h,void *p,uint32_t n,uint32_t *ip,uint16_t *port){
    return (int)pin_abi()->net_udp_recvfrom(h,p,n,ip,port);
}
#endif
void cart_services(struct cart_engine2 *e){
    e->pgl.surface.base.v1.features|=CART_SAVE|CART_AUDIO;
    e->save_read=save_read;e->save_write=save_write;
    e->audio_open=open_audio;e->audio_write=pin_abi()->audio_write;e->audio_close=pin_abi()->audio_close;
#ifdef PIN_CART_UDP
    e->pgl.surface.base.v1.features|=CART_UDP;
    e->udp_open=pin_abi()->net_udp_open;e->udp_send=send_udp;e->udp_recv=recv_udp;e->udp_close=pin_abi()->net_close;
#endif
}
int pin_main(int argc,char **argv){
    const struct pin_engine_launch *l=pin_engine_launch();
    if(!l||!l->format||strcmp(l->format,"pinstant")||l->content_count!=1||
       !pin_abi()->mem_icache_sync)return 1;
    struct pin_stat st;
    const char *path=pin_engine_content(0);
    if(!path||pin_abi()->fs_stat(PIN_ROOT_GAME,path,&st)<0||st.type!=PIN_FT_FILE||
       st.size>PCART_MAX||st.size<384+32+256||st.size%16)return 2;
    size_t n=0;
    void *data=pin_game_load(path,&n);
    if(!data||n>PCART_MAX||n<384+32+256||n%16){free(data);return 2;}
    if(n==st.size && !memcmp(data,"PCT3",4))return full_run(data,n,l);
    if(pin_fb_init(&fb,320,240)){free(data);return 3;}
    pin_log("PCART loading %s %u bytes\n",l->game_id,(unsigned)n);
    int result=cart_run(data,n,l->game_id,l->game_version);
    pin_log("PCART exit %d after %u frames\n",result,shown);
    pin_fb_free(&fb);
    return result||quit?4:0;
}
