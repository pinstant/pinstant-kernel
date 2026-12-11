/* GPL-2.0-or-later. Production FIFO with independently delayed bin/render lanes. */
#include "v3d_job_queue.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint64_t clock_us;
static uint32_t counters[3];
static unsigned bins,renders,computes,aborted,clean_stage;
static int ready;
static uint64_t begun[4096],retired[4096];static unsigned nb,nr;
static uint64_t now(void){return clock_us;}
static uint32_t counter(int kind){return counters[kind==1?0:kind==0?1:2];}
static void kick(const struct v3d_submit_cl*s,int bin){assert(s->rcl_end>s->rcl_start);if(bin)bins++;else renders++;}
static int service(void){return 0;}
static void abort_gpu(int e){assert(e<0);aborted++;}
static void compute(const struct v3d_submit_csd*s){(void)s;computes++;}
static void clean_start(int l2){clean_stage=l2+1;}
static int clean_done(int l2){assert(clean_stage==(unsigned)l2+1);return ready;}
static void begin(uint64_t ticket){assert(nb<4096);begun[nb++]=ticket;}
static void retire(uint64_t ticket){assert(nr<4096);retired[nr++]=ticket;}
static const struct v3d_cl_io io={now,counter,kick,service,abort_gpu,compute,clean_start,clean_done};
static struct v3d_job_queue q;
static struct v3d_submit_cl cl={.bcl_start=16,.bcl_end=32,.rcl_start=64,.rcl_end=128};
static void fresh(void){
 memset(&q,0,sizeof(q));q.engine.io=&io;q.prefetch_enabled=1;q.begin_ticket=begin;q.retired_ticket=retire;
 memset(counters,0,sizeof(counters));clock_us=0;bins=renders=computes=aborted=clean_stage=nb=nr=0;ready=1;
}
static uint64_t submit(unsigned flags,uint64_t timeout){uint64_t ticket=0;struct v3d_submit_cl j=cl;j.flags=flags;assert(!v3d_queue_admit(&q,&j,0,timeout,&ticket));return ticket;}
static void poll(void){v3d_queue_poll(&q);}
int main(void){
 fresh();assert(submit(0,1000)==1);assert(submit(V3D_SUBMIT_CL_BIN_INDEPENDENT,1000)==2);
 assert(bins==1&&!renders&&!q.prefetched);
 counters[0]++;poll();assert(renders==1&&bins==2&&q.prefetched==1&&nb==2);
 assert(v3d_queue_status(&q,1)==1&&v3d_queue_status(&q,2)==1);
 counters[0]++;poll();assert(q.prefetched==2&&renders==1&&!nr); // no early render or fence
 counters[1]++;poll();assert(nr==1&&retired[0]==1&&renders==2&&bins==2&&q.count==1);
 assert(!v3d_queue_status(&q,1)&&v3d_queue_status(&q,2)==1);
 counters[1]++;poll();assert(!q.count&&q.engine.completed==2&&nr==2&&retired[1]==2);
 assert(begun[0]==1&&begun[1]==2&&q.prefetches==1);
 // Earlier render finishes while the prefetched bin is still working.
 fresh();submit(0,1000);submit(V3D_SUBMIT_CL_BIN_INDEPENDENT,1000);counters[0]++;poll();
 counters[1]++;poll();assert(q.engine.phase==V3D_CL_BIN&&bins==2&&renders==1&&!q.prefetched);
 counters[0]++;poll();assert(q.engine.phase==V3D_CL_RENDER&&renders==2&&bins==2);
 counters[1]++;poll();assert(!q.count&&nr==2);
 // A real geometry dependency keeps the old serial behavior.
 fresh();submit(0,1000);submit(0,1000);counters[0]++;poll();assert(bins==1&&!q.prefetched);
 counters[1]++;poll();assert(bins==2&&renders==1&&!q.prefetched);
 // A compute job is a barrier: never scan past it for a later CL.
 fresh();submit(0,1000);struct v3d_submit_csd csd={0};uint64_t ticket;
 assert(!v3d_queue_admit(&q,&csd,1,1000,&ticket));submit(V3D_SUBMIT_CL_BIN_INDEPENDENT,1000);
 counters[0]++;poll();assert(bins==1&&!q.prefetched);counters[1]++;poll();assert(computes==1&&bins==1);
 ready=0;counters[2]++;poll();assert(clean_stage==1&&bins==1);ready=1;poll();assert(bins==2&&computes==1&&nr==2);
 // A prefetched bin cannot bypass its predecessor's cache completion.
 fresh();ready=0;submit(V3D_SUBMIT_CL_FLUSH_CACHE,1000);submit(V3D_SUBMIT_CL_BIN_INDEPENDENT,1000);
 counters[0]++;poll();counters[0]++;counters[1]++;poll();assert(q.prefetched==2&&q.engine.phase==V3D_CL_TMU_CLEAN&&renders==1&&!nr);
 ready=1;poll();assert(nr==1&&renders==2&&bins==2);
 // Timeout is anchored to the actual prefetch start, not adoption.
 fresh();submit(0,1000);submit(V3D_SUBMIT_CL_BIN_INDEPENDENT,10);counters[0]++;poll();clock_us=11;poll();
 assert(aborted==1&&q.engine.error==-1&&!nr&&v3d_queue_status(&q,2)==-1);
 // Thousands of descriptor/ring/counter wraps; every begin and retire once.
 fresh();for(unsigned batch=0;batch<80;batch++){
  for(unsigned i=0;i<32;i++)submit(i?V3D_SUBMIT_CL_BIN_INDEPENDENT:0,1000);
  uint64_t rejected=99;assert(v3d_queue_admit(&q,&cl,0,1000,&rejected)==-11&&rejected==99);
  while(q.count){
   if(q.engine.phase==V3D_CL_BIN||q.prefetched==1)counters[0]++;
   if(q.engine.phase==V3D_CL_RENDER)counters[1]++;
   poll();
  }
 }
 assert(nb==2560&&nr==2560&&q.engine.completed==2560&&q.prefetches>1000&&!aborted);
 for(unsigned i=0;i<nr;i++)assert(begun[i]==i+1&&retired[i]==i+1);
 puts("GPU bin/render pipeline PASS: simultaneous independent stages, dependencies/cache gates, adoption without re-kick, partial fences, compute barriers, timeout, capacity and 2560 ring/counter wraps");
}
