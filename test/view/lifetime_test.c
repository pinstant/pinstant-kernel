// Actual viewer with asynchronous JPEG worker and rapid BO replacement.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "view.h"
#include "view_host.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sched.h>
#include <time.h>
_Thread_local int view_host_foreground;
int view_host_core3=1;
static _Atomic uint64_t clock_ticks=1000000;
static _Atomic int stop_worker, stop_net, hold_worker, app_owns_core;
static _Atomic unsigned submitted,finished,contended,got_frames,source_calls,cached_frames;
static _Atomic(void (*)(void)) mailbox;
static uint32_t *pixels;
uint64_t read_cntpct(void){return atomic_fetch_add(&clock_ticks,10);}
uint32_t read_cntfrq(void){return 1000000;}
void dbg_log(const char *s){(void)s;}
int hvs_planes(struct hvs_plane *p,int max){
 assert(view_host_foreground&&max>=1&&pixels);atomic_fetch_add(&source_calls,1);
 p[0]=(struct hvs_plane){pixels,320,180,1280,0,0,1920,1080,4095,-1,0};return 1;
}
int hvs_overlay_argb(int i){(void)i;return 0;}
int vinput_remote_pad(int k,uint32_t b,uint32_t m,int a,int v){(void)k;(void)b;(void)m;(void)a;(void)v;return 0;}
int vinput_remote_mouse(int t,int c,int v,int v2){(void)t;(void)c;(void)v;(void)v2;return 0;}
int pointer_abi_get(struct pin_pointer_state *p){memset(p,0,sizeof *p);return 0;}
void remote_view_key(int u,int m,int d){(void)u;(void)m;(void)d;}
void remote_view_release(void){}
int smp_run_on(uint32_t core,void (*fn)(void)){
 assert(core==3);void (*expected)(void)=0;
 if(atomic_load(&app_owns_core)||!atomic_compare_exchange_strong(&mailbox,&expected,fn)){
  atomic_fetch_add(&contended,1);return -1;
 }
 atomic_fetch_add(&submitted,1);return 0;
}
static void *worker(void *unused){
 (void)unused;
 while(!atomic_load(&stop_worker)){
  void (*fn)(void)=atomic_load(&mailbox);
  if(!fn||atomic_load(&hold_worker)){sched_yield();continue;}
  assert(!view_host_foreground);fn();atomic_store(&mailbox,0);atomic_fetch_add(&finished,1);
 }
 return 0;
}
static void msg(const char *s){view_msg(s,(uint32_t)strlen(s));}
static void take(void){
 const uint8_t *p;uint32_t n;
 if(view_frame(&p,&n)){assert(n>100&&p[0]==255&&p[1]==216);atomic_fetch_add(&got_frames,1);view_sent();msg("a");}
}
static void capture_replace(unsigned generation){
 view_host_foreground=1;
 uint32_t *next=malloc(320*180*4);assert(next);
 for(unsigned i=0;i<320*180;i++)next[i]=(generation*7919u+i)&0xffffff;
 free(pixels);pixels=next;
 atomic_fetch_add(&clock_ticks,4000);
 view_foreground();
 /* Freed immediately after the bounded call: neither network nor core3
  * may retain any pointer to this allocation. ASan catches old behavior. */
 free(pixels);pixels=0;
 view_host_foreground=0;
}
static void *network(void *unused){
 (void)unused;unsigned i=0;
 while(!atomic_load(&stop_net)){
  view_work();take();
  uint8_t *copy;unsigned cw,ch;uint32_t age;
  if(!view_snapshot_copy(&copy,&cw,&ch,&age)){
   assert(cw<=1280&&ch<=720&&cw&&ch);volatile uint8_t last=copy[(size_t)cw*ch*4-1];(void)last;
   free(copy);atomic_fetch_add(&cached_frames,1);
  }
  if(++i%97==0)msg((i&1)?"s 640 55 30 25":"s 960 60 30 25");
  if(i%389==0){view_close();while(view_open()&& !atomic_load(&stop_net))sched_yield();}
  struct timespec delay={0,200000};nanosleep(&delay,0);
 }
 return 0;
}
int main(void){
 pthread_t w,n;assert(!pthread_create(&w,0,worker,0));assert(!view_open());msg("s 640 60 60 60");
 // Deterministic outstanding-job close/reopen, with its source BO freed.
 atomic_store(&hold_worker,1);
 for(unsigned i=0;!atomic_load(&submitted)&&i<1000;i++)capture_replace(i);
 assert(atomic_load(&submitted));
 view_close();assert(view_open()==-1); // pending job owns private buffers
 atomic_store(&hold_worker,0);
 while(!atomic_load(&finished)) { sched_yield(); }
 assert(!view_open());
 unsigned before=atomic_load(&source_calls);
 for(int i=0;i<100;i++){view_work();view_present(9000);view_foreground();}
 assert(atomic_load(&source_calls)==before); // net/worker never read HVS
 // Actual foreground/network/worker concurrency with repeated frees/resizes.
 assert(!pthread_create(&n,0,network,0));
 for(unsigned i=0;i<3000;i++){
  atomic_store(&app_owns_core,(i/100)%2); // native app worker contention
  capture_replace(i);
  struct timespec delay={0,50000};nanosleep(&delay,0);
 }
 atomic_store(&stop_net,1);pthread_join(n,0);view_close();
 while(atomic_load(&mailbox))sched_yield();
 atomic_store(&stop_worker,1);pthread_join(w,0);
 fprintf(stderr,"counts slices=%u jobs=%u busy=%u frames=%u\n",atomic_load(&source_calls),atomic_load(&submitted),atomic_load(&contended),atomic_load(&got_frames));
 assert(atomic_load(&source_calls)>50&&atomic_load(&submitted)>2&&atomic_load(&contended)>2&&atomic_load(&got_frames)>2&&atomic_load(&cached_frames)>2);
 printf("viewer lifetime: %u capture slices, %u async JPEG jobs, %u core3-busy fallbacks, %u frames; rapid BO free/resize/close/reopen passed\n",atomic_load(&source_calls),atomic_load(&submitted),atomic_load(&contended),atomic_load(&got_frames));
}
