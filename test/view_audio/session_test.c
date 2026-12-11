// GPL-2.0-or-later. Production packet/credit state with the real monitor ring.
#include "../../src/kernel/audio_monitor.h"
#include "../../src/net/view_audio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int16_t pcm[960*2];
static uint32_t le32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void push(uint64_t first){for(unsigned i=0;i<960;i++){pcm[i*2]=(int16_t)i;pcm[i*2+1]=(int16_t)-i;}audio_monitor_push(pcm,960,first,960);}
int main(void){
    const uint8_t *p;uint32_t n;char text[64];
    assert(!audio_monitor_enabled() && !view_audio_frame(&p,&n,0));
    assert(!view_audio_open() && audio_monitor_enabled());assert(view_audio_open()<0);
    view_audio_hello(text,sizeof text);assert(!strcmp(text,"audio 1 48000 2 s16le 960"));
    push(0);assert(view_audio_busy());assert(view_audio_frame(&p,&n,0));assert(n==3872 && !memcmp(p,"PAUD",4));
    assert(le32(p+8)==48000 && le32(p+16)==960 && le32(p+24)==0);
    for(unsigned i=0;i<960;i++){assert((int16_t)(p[32+i*4]|p[33+i*4]<<8)==(int16_t)i);assert((int16_t)(p[34+i*4]|p[35+i*4]<<8)==-(int16_t)i);}
    uint8_t copy[VIEW_AUDIO_BYTES];memcpy(copy,p,n);push(960);assert(!view_audio_frame(&p,&n,1));assert(!memcmp(copy,p,n));
    view_audio_sent();assert(view_audio_frame(&p,&n,1));view_audio_sent();
    for(int i=2;i<4;i++){push((uint64_t)i*960);assert(view_audio_frame(&p,&n,(uint32_t)i));view_audio_sent();}
    push(3840);assert(!view_audio_frame(&p,&n,10));view_audio_msg((const uint8_t *)"a junk",6,11);assert(!view_audio_frame(&p,&n,12));
    view_audio_work(199);assert(audio_monitor_enabled());view_audio_work(200);assert(view_audio_stalled()&&!audio_monitor_enabled());
    view_audio_msg((const uint8_t *)"a",1,201);assert(view_audio_stalled()&&!audio_monitor_enabled());
    view_audio_close();assert(!audio_monitor_enabled());
    assert(!view_audio_open());view_audio_work(10);view_audio_work(210);assert(view_audio_stalled()&&!audio_monitor_enabled());view_audio_close();
    // A blocked first TCP packet must time out even with three unused credits.
    assert(!view_audio_open());push(10000);assert(view_audio_frame(&p,&n,0xfffffff0u));
    view_audio_work(0xfffffff0u+200u);assert(view_audio_stalled()&&!audio_monitor_enabled());view_audio_close();
    // Close/reopen cannot consume old-session PCM or stale in-flight buffers.
    assert(!view_audio_open());assert(!view_audio_frame(&p,&n,1));push(20000);assert(view_audio_frame(&p,&n,1));
    view_audio_sent();view_audio_msg((const uint8_t *)"a",1,2);assert(!view_audio_stalled());view_audio_close();view_audio_close();
    puts("PASS audio session: exact wire PCM, immutable partial send, credits, invalid messages, first-packet/credit stalls, clock wrap, session isolation");return 0;
}
