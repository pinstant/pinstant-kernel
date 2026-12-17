/* SPDX-License-Identifier: GPL-2.0-or-later
 * PS101 cart output. GPT is already running in the dashboard. */
#include "speaker.h"
static int CART_CALL speaker_close(void){
    if(!dl1.active)return 0;
    for(unsigned i=0;i<8192;i++)dl1_ring[i]=0;
    dl1_clean(0,8192);
    amp_off();
    codec_off();
    route_off();
    dl1_close();
    return ready_state()?0:-1;
}
static int CART_CALL speaker_open(uint32_t rate,uint32_t channels){
    if(!speaker_ready()||dl1_open(rate,channels)<0)return -1;
    route_on();
    DL1_REG(0x10)=3;
    pause_ms(5);
    if(!codec_on()){
        codec_off();route_off();dl1_close();return -1;
    }
    if(!amp_on()){speaker_close();return -1;}

    return 48000;
}
static int CART_CALL speaker_write(const void *data,uint32_t frames){
    if(!dl1.active||!data)return -1;
    if(!healthy()){speaker_close();return -1;}
    /* Bound the output to the tested melody peak. */
    int16_t buf[512];
    if(frames>256)frames=256;
    for(unsigned i=0;i<frames*2;i++){
        int v=((const int16_t *)data)[i]/4;
        buf[i]=v>1024?1024:v< -1024?-1024:v;
    }
    /* DMA runs zeroes during cart setup. Synchronize on first PCM. */
    if(!dl1.started){
        unsigned pos=DL1_REG(0x44)-(unsigned)dl1_ring;
        if(pos>=sizeof dl1_ring){speaker_close();return -1;}
        dl1.started=1;dl1.head=pos/4;dl1.queued=512;
        dl1.last=REG(0x10008028);
    }
    int rc=dl1_write(buf,frames);
    if(rc<0)speaker_close();
    return rc;
}
void ps101_cart_audio(struct cart_engine2 *host){
    if(!speaker_ready())return;
    host->audio_open=speaker_open;
    host->audio_write=speaker_write;
    host->audio_close=speaker_close;
    host->pgl.surface.base.v1.features|=CART_AUDIO;
}

/* The SDK stream mixes at source rate. Convert 22050 Hz stereo to 48000
 * using the exact 147:320 ratio. Open the amp only once PCM arrives. */
#include "services.h"
static unsigned phase,submitted;
static int16_t previous[2];
static int stream_open(unsigned rate){
    if(rate!=22050||!speaker_ready())return -1;
    phase=submitted=0;
    previous[0]=previous[1]=0;
    return 0;
}
static int stream_queued(void){
    if(!dl1.active)return 0;
    if(dl1.started&&REG(0x10008028)-dl1.last>2080000){
        speaker_close();submitted=0;return 0;
    }
    if(speaker_write(previous,0)<0)return -1;
    unsigned n=dl1.queued*147/320;
    return n<submitted?n:submitted;
}
static int stream_write(const int16_t *src,unsigned frames){
    unsigned used=0;
    if(!frames)return 0;
    if(!dl1.active&&speaker_open(48000,2)<0)return -1;
    while(used<frames){
        if(stream_queued()<0||!dl1.active)return -1;
        unsigned room=4096-dl1.queued;
        if(room>256)room=256;
        unsigned n=0;
        int16_t pcm[512];
        while(used<frames&&n+3<=room){
            while(phase<320){
                for(int c=0;c<2;c++)
                    pcm[2*n+c]=(previous[c]*(320-(int)phase)+src[c]*(int)phase)/320;
                phase+=147;n++;
            }
            phase-=320;
            previous[0]=src[0];previous[1]=src[1];src+=2;used++;
        }
        if(!n)break;
        if(speaker_write(pcm,n)!=(int)n)return -1;
    }
    submitted=submitted+used>4096?4096:submitted+used;
    return used;
}
static void stream_close(void){speaker_close();}
void ps101_stream_services(struct ps101_services *s){
    s->stream_open=stream_open;s->stream_write=stream_write;
    s->stream_queued=stream_queued;s->stream_close=stream_close;
}
