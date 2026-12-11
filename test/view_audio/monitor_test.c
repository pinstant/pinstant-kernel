// GPL-2.0-or-later. Include production module to exercise try-lock contention.
#include "../../src/kernel/audio_monitor.c"
#include <assert.h>
#include <stdio.h>
static int16_t ring[4096*2];
static void fill(uint64_t first) {
    for(uint32_t i=0;i<4096;i++){uint32_t at=(uint32_t)((first+i)%4096);ring[at*2]=(int16_t)(first+i);ring[at*2+1]=(int16_t)~(first+i);}
}
static void push(uint64_t first,uint32_t n) {fill(first);audio_monitor_push(ring,4096,first,n);}
static void check(struct audio_monitor_packet *p,uint64_t first) {
    assert(p->first_frame==first);
    for(unsigned i=0;i<AUDIO_MONITOR_FRAMES;i++){assert(p->pcm[i*2]==(int16_t)(first+i));assert(p->pcm[i*2+1]==(int16_t)~(first+i));}
}
int main(void) {
    struct audio_monitor_packet p;
    push(0,960);assert(!audio_monitor_take(&p));
    audio_monitor_set(1);push(3800,480);assert(!audio_monitor_take(&p));push(4280,480);assert(audio_monitor_take(&p));check(&p,3800);assert(p.flags&AUDIO_MONITOR_DISCONTINUITY);
    assert(!audio_monitor_take(&p));
    for(unsigned i=0;i<12;i++)push(4760+i*960,960);
    assert(audio_monitor_take(&p));check(&p,4760+11*960);assert(p.flags&AUDIO_MONITOR_OVERFLOW);
    push(20000,120);audio_monitor_gap();push(30000,960);assert(audio_monitor_take(&p));check(&p,30000);assert(p.flags&AUDIO_MONITOR_DISCONTINUITY);
    push(40000,1920);assert(audio_monitor_take(&p));check(&p,40960);
    assert(take_lock());push(50000,960);drop_lock();assert(!audio_monitor_take(&p));push(50960,960);assert(audio_monitor_take(&p));check(&p,50960);assert(p.flags&AUDIO_MONITOR_OVERFLOW);
    push(60000,960);audio_monitor_set(0);assert(!audio_monitor_take(&p));audio_monitor_set(1);assert(!audio_monitor_take(&p));push(70000,960);assert(audio_monitor_take(&p));check(&p,70000);
    head=tail=UINT32_MAX-1;sequence=UINT32_MAX-1;
    push(80000,960);push(80960,960);push(81920,960);
    assert(audio_monitor_take(&p));check(&p,81920);assert(p.sequence==0);
    audio_monitor_set(0);puts("PASS monitor: disabled consent, ring wrap, exact stereo, partial/gap/cap, latest/drop, try-lock, epoch isolation");return 0;
}
