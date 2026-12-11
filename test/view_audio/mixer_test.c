// GPL-2.0-or-later. The real mixer/IEC958 path with optional final-output monitor.
#include "../../src/kernel/audio.h"
#include "../../src/kernel/audio_monitor.h"
#include "../../src/kernel/hdmi_audio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s){(void)s;}
void dbg_logdec(const char *s,long n){(void)s;(void)n;}
void dbg_loghex(const char *s,unsigned long n){(void)s;(void)n;}
static int16_t source[12000*2],played[9600*2],reference[9600*2];
static uint32_t baseline[HDA_RING_FRAMES*2];
static void run(int monitor){
    audio_monitor_set(0);host_hda_pos=0;audio_set_master(128);audio_mute(0);audio_init();audio_pump();
    int voice=audio_stream_open(48000,2);assert(voice>=0);audio_set_volume(voice,128,0);
    assert(audio_stream_write(voice,source,12000)==12000);
    audio_monitor_set(monitor);unsigned packets=0;int peak=0;
    for(unsigned step=0;step<50;step++){
        unsigned first=step*192;
        const uint32_t *hw=host_hda_ring();
        for(unsigned i=0;i<192;i++)for(unsigned c=0;c<2;c++)played[(first+i)*2+c]=(int16_t)(hw[((first+i)%HDA_RING_FRAMES)*2+c]>>12);
        host_hda_pos=(first+192)%HDA_RING_FRAMES;audio_pump();
        struct audio_monitor_packet packet;
        if(audio_monitor_take(&packet)){
            assert(monitor && packet.first_frame==packets*960u);
            assert(!memcmp(packet.pcm,played+packet.first_frame*2,sizeof packet.pcm));
            for(unsigned i=0;i<1920;i++){int v=packet.pcm[i];if(v<0)v=-v;if(v>peak)peak=v;}
            packets++;
        }
    }
    if(!monitor){assert(!packets);memcpy(baseline,host_hda_ring(),sizeof baseline);memcpy(reference,played,sizeof reference);}
    else {assert(packets==10 && peak>500 && peak<5000);assert(!memcmp(reference,played,sizeof reference));assert(!memcmp(baseline,host_hda_ring(),sizeof baseline));}
    audio_monitor_set(0);audio_stream_close(voice);
}
int main(void){
    for(unsigned i=0;i<12000;i++){source[i*2]=(int16_t)((int)(i%600)*50-15000);source[i*2+1]=(int16_t)-source[i*2];}
    run(0);run(1);
    puts("PASS real mixer: 200 ms monitor PCM equals played post-volume/master IEC958 samples; enabled/disabled HDMI ring byte-identical");return 0;
}
