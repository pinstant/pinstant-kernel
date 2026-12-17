// SPDX-License-Identifier: GPL-2.0-only
// Built with the SDK z26 port. See sdk/ports/atari2600 for source and licences.
#include "pocket.h"
#include "a26.h"
#include "sdl_keys.h"
void a26_log(const char *fmt,...){}
void a26_audio_push(uint8_t a,uint8_t b){}

int atari_play(int index,unsigned limit){
    unsigned size=0;
    const void *data=library_open(index,&size);
    int valid=data&&size<=524288&&a26_load(data,size,library_name(index))>=0;
    library_close();
    if(!valid)return 0;
    a26_set_switches(1,0,0);
    a26_use_pads(0);
    unsigned prev=0,paused=0,frames=0;
    int varied=0;
    if(!limit)release(KEY_A|START);
    while(!limit||frames<limit){
        unsigned t=ticks(),k=limit?(frames==60?START:frames==90?KEY_A:0):buttons();
        if((k&FN)||(k&(L1|R1))==(L1|R1))break;
        if((k&~prev)&X)paused^=1;
        prev=k;
        a26_set_key(SDLK_LEFT,!!(k&LEFT));a26_set_key(SDLK_RIGHT,!!(k&RIGHT));
        a26_set_key(SDLK_UP,!!(k&UP));a26_set_key(SDLK_DOWN,!!(k&DOWN));
        a26_set_key(SDLK_LCTRL,!!(k&KEY_A));a26_set_key(SDLK_RSHIFT,!!(k&KEY_B));
        a26_set_key(SDLK_F1,!!(k&START));a26_set_key(SDLK_F2,!!(k&SELECT));
        if(!paused)a26_run_frame();
        int w,h,first;
        const uint8_t *src=a26_frame(&w,&h,&first),*p=a26_palette();
        unsigned pal[128];
        for(int i=0;i<128;i++)pal[i]=(p[3*i]<<16)|(p[3*i+1]<<8)|p[3*i+2];
        if(w<320||h<1||!src)break;
        unsigned lines=a26_is_pal()?256:240;
        if(lines>(unsigned)h)lines=h;
        for(unsigned y=0;y<480;y++){
            const uint8_t *row=src+w*(y*lines/480);
            unsigned *dst=(unsigned*)fb+y*640;
            for(int x=0;x<160;x++){
                unsigned c=pal[row[2*x]&127];
                if(limit&&frames>100&&c!=pal[src[0]&127])varied=1;
                dst[0]=dst[1]=dst[2]=dst[3]=c;dst+=4;
            }
        }
        if(paused)drawStringAA("Pause",8,230,PINK,2);
        flip();frames++;
        if(!limit)while(ticks()-t<(a26_lines_in_frame()>285?480000u:400000u));
    }
    if(!limit)release(FN|L1|R1);
    return !limit||varied;
}
