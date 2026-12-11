// GPL-2.0-or-later. One serialized mixer producer and one network/control owner.
#include "../../src/kernel/audio_monitor.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#define THREAD DWORD WINAPI
#define ARG LPVOID
static void pause_thread(void){SwitchToThread();}
#else
#include <pthread.h>
#include <sched.h>
#define THREAD void *
#define ARG void *
static void pause_thread(void){sched_yield();}
#endif
static uint32_t done,received;
static THREAD producer(ARG unused){
    (void)unused;int16_t pcm[960*2];
    for(uint32_t p=0;p<20000;p++){
        uint64_t first=(uint64_t)p*960;
        for(unsigned i=0;i<960;i++){pcm[i*2]=(int16_t)(first+i);pcm[i*2+1]=(int16_t)~(first+i);}
        audio_monitor_push(pcm,960,first,960);
        if(!(p%32))pause_thread();
    }
    __atomic_store_n(&done,1,__ATOMIC_RELEASE);return 0;
}
static THREAD consumer(ARG unused){
    (void)unused;struct audio_monitor_packet p;
    while(!__atomic_load_n(&done,__ATOMIC_ACQUIRE) || audio_monitor_pending()){
        if(audio_monitor_take(&p)){
            for(unsigned i=0;i<960;i++){assert(p.pcm[i*2]==(int16_t)(p.first_frame+i));assert(p.pcm[i*2+1]==(int16_t)~(p.first_frame+i));}
            received++;
            if(!(received%128)){audio_monitor_set(0);assert(!audio_monitor_take(&p));audio_monitor_set(1);}
        }else pause_thread();
    }
    return 0;
}
int main(void){
    audio_monitor_set(1);
#ifdef _WIN32
    HANDLE a=CreateThread(NULL,0,producer,NULL,0,NULL),b=CreateThread(NULL,0,consumer,NULL,0,NULL);
    WaitForSingleObject(a,INFINITE);WaitForSingleObject(b,INFINITE);CloseHandle(a);CloseHandle(b);
#else
    pthread_t a,b;assert(!pthread_create(&a,0,producer,0));assert(!pthread_create(&b,0,consumer,0));pthread_join(a,0);pthread_join(b,0);
#endif
    audio_monitor_set(0);assert(received);printf("PASS SMP monitor: %u consistent latest packets from 20000 producer packets, contention/consent changes never block writer\n",received);return 0;
}
