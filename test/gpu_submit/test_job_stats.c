/* GPL-2.0-or-later. Production FIFO/engine driving the read-only job diagnostics. */
#include "v3d_job_queue.h"
#include "v3d_job_stats.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static uint64_t now;
static uint32_t counters[3];
static int clean[2]={1,1};
static uint64_t clock_us(void){return now;}
static uint32_t counter(int kind){return counters[kind];}
static int service(void){return 0;}
static void abort_gpu(int error){(void)error;abort();}
static void kick(const struct v3d_submit_cl *s,int bin){(void)s;(void)bin;}
static void compute(const struct v3d_submit_csd *s){(void)s;}
static void clean_start(int l2){(void)l2;}
static int clean_done(int l2){return clean[l2];}
static void begin_ticket(uint64_t t){(void)t;}
static void retired_ticket(uint64_t t){(void)t;}
static const struct v3d_cl_io io={.now_us=clock_us,.counter=counter,.kick=kick,
    .service=service,.abort=abort_gpu,.compute=compute,.clean_start=clean_start,.clean_done=clean_done};
static struct v3d_job_queue q;
static struct v3d_job_stats *s;
/* Mirrors v3d.c gpu_observe()/admission order exactly. */
static void observe(void){
    v3d_js_observe(s,now,(unsigned)q.engine.phase,q.engine.issued,q.engine.completed,q.issued,q.prefetched);
}
static void poll(void){v3d_queue_poll(&q);observe();}
static uint64_t admit(int csd,uint32_t tag,unsigned flags,int bin,const uint32_t *h,uint32_t n){
    uint64_t t=0,before=q.issued;
    v3d_queue_poll(&q);observe();
    if(csd){
        struct v3d_submit_csd c={{1u<<16,1u<<16,1u<<16,0,7,tag,0}};
        assert(!v3d_queue_admit(&q,&c,1,1000000,&t));
        uint32_t key[V3D_JS_KEY]={tag,0,1,1,1};
        assert(q.issued==before+1);v3d_js_admit(s,q.issued,1,key,8,h,n,now,q.engine.completed);
    } else {
        struct v3d_submit_cl c={.bcl_start=0x100,.bcl_end=bin?0x180:0x100,.rcl_start=0x1000,.rcl_end=0x1040,.flags=flags};
        assert(!v3d_queue_admit(&q,&c,0,1000000,&t));
        uint32_t key[V3D_JS_KEY]={tag,0,0,0x40,flags|(bin?0x100u:0)};
        assert(q.issued==before+1);v3d_js_admit(s,q.issued,0,key,bin?0x80:0,h,n,now,q.engine.completed);
    }
    observe();
    return t;
}
static void reset(void){
    memset(s,0,sizeof *s);
    q=(struct v3d_job_queue){.engine={.io=&io},.begin_ticket=begin_ticket,.retired_ticket=retired_ticket};
    now+=1000000;counters[0]=counters[1]=counters[2]=0;
}
static const struct v3d_js_class *class_of(uint32_t tag,int compute){
    for(unsigned i=0;i<V3D_JS_CLASSES;i++)
        if(s->pub.cls[i].used && s->pub.cls[i].key[0]==tag && s->pub.cls[i].compute==compute)return &s->pub.cls[i];
    return 0;
}
int main(void){
    s=calloc(1,sizeof *s);assert(s);
    reset();
    /* 1. Render-only CL, then a CSD with a disjoint BO set: the CSD lane is idle
     * for the whole render while its job waits; counted as disjoint. */
    uint32_t a[]={1,2,3},b[]={10,11},c[]={2,20},every[]={7,30},every2[]={7,31},every3[]={7,32};
    admit(0,0xA0,0,0,a,3);                  /* ticket 1 starts RENDER */
    now+=100;
    admit(1,0xC0,0,0,b,2);                  /* waits behind render from +100 */
    now+=900;counters[0]++;poll();          /* render done at +1000; compute starts */
    assert(s->pub.gate_us[1][V3D_JS_DISJOINT]==900 && !s->pub.gate_us[1][V3D_JS_SPECIFIC]);
    assert(s->pub.retired[0]==1 && class_of(0xA0,0)->exec_us==1000 && class_of(0xA0,0)->n==1);
    now+=300;counters[2]++;poll();          /* compute + both cleans ready */
    assert(s->pub.retired[1]==1 && class_of(0xC0,1)->exec_us==300 && class_of(0xC0,1)->queued_us==900);
    assert(s->pub.gate_jobs[1][V3D_JS_DISJOINT]==1 && s->pub.gate_jobs[0][V3D_JS_GATES]==1);
    assert(class_of(0xC0,1)->gate_n[V3D_JS_DISJOINT]==1 && class_of(0xC0,1)->gate_us[V3D_JS_DISJOINT]==900);
    assert(class_of(0xC0,1)->work==8 && class_of(0xC0,1)->bos_max==2);
    assert(s->pub.busy_us==1300 && s->pub.idle_queued_us==0);
    assert(s->pub.common_bos==0);          /* {1,2,3} and {10,11} share nothing */
    /* 2. A BO shared with the running job that not every job uses: specific. */
    reset();
    uint32_t other[]={50};
    admit(0,0xA9,0,0,other,1);now+=1;counters[0]++;poll(); /* nothing is common to all jobs */
    admit(0,0xA0,0,0,a,3);now+=50;
    admit(1,0xC1,0,0,c,2);                  /* shares handle 2 with ticket 1 */
    now+=450;counters[0]++;poll();
    assert(s->pub.gate_us[1][V3D_JS_SPECIFIC]==450 && !s->pub.gate_us[1][V3D_JS_DISJOINT]);
    now+=10;counters[2]++;poll();
    assert(s->pub.gate_jobs[1][V3D_JS_SPECIFIC]==1 && s->pub.shared_hist[0]==1);
    /* 3. Sharing only a BO that every admitted job references: common-only. */
    reset();
    admit(0,0xA0,0,0,every,2);now+=20;
    admit(1,0xC2,0,0,every2,2);now+=80;
    assert(s->pub.common_bos==1);
    counters[0]++;poll();
    assert(s->pub.gate_us[1][V3D_JS_COMMON_ONLY]==80 && !s->pub.gate_us[1][V3D_JS_SPECIFIC]);
    /* 4. The reverse gate: a CL waits behind compute and its cache cleans. */
    admit(0,0xA1,0,0,every3,2);now+=40;     /* compute running, CL queued */
    clean[0]=0;counters[2]++;poll();        /* compute done, TMU clean pending */
    assert(q.engine.phase==V3D_CL_TMU_CLEAN);
    now+=5;clean[0]=1;poll();               /* cleans finish; render starts */
    assert(s->pub.gate_us[0][V3D_JS_COMMON_ONLY]==45);
    assert(class_of(0xC2,1)->exec_us==40 && class_of(0xC2,1)->clean_us==5);
    now+=7;counters[0]++;poll();
    assert(class_of(0xA1,0)->exec_us==7 && class_of(0xA1,0)->queued_us==45 && !q.count);
    /* 5. Idle is split by whether work was queued; an idle gap relearns common BOs. */
    uint64_t empty=s->pub.idle_empty_us;
    now+=600000;poll();
    assert(s->pub.idle_empty_us==empty);    /* unchanged state: polls are O(1), the interval stays open */
    admit(0,0xA2,0,0,0,0);                  /* the next change closes it */
    assert(s->pub.idle_empty_us==empty+600000 && !s->pub.idle_queued_us && !s->common_valid);
    now+=2;counters[0]++;poll();
    /* Many polls of an unchanged busy state attribute exactly the elapsed time. */
    admit(0,0xA3,0,0,0,0);
    for(unsigned i=0;i<1000;i++){now+=1;poll();}
    counters[0]++;poll();
    assert(class_of(0xA3,0)->exec_us==1000);
    v3d_js_drain(s,0,11);v3d_js_drain(s,1,13);v3d_js_drain(s,1,2);v3d_js_drain(s,2,9);
    assert(s->pub.drain_calls[0]==1 && s->pub.drain_us[1]==15 && s->pub.drain_calls[1]==2 && s->pub.drain_us[2]==9);
    /* 6. Binning: serial bin time, then an overlapped prefetched bin is reported
     * separately from the render it overlaps. */
    reset();q.prefetch_enabled=1;
    admit(0,0xB0,0,1,a,3);                  /* BIN */
    assert(q.engine.phase==V3D_CL_BIN);
    now+=30;counters[1]++;poll();           /* -> RENDER */
    admit(0,0xB1,V3D_SUBMIT_CL_BIN_INDEPENDENT,1,b,2); /* prefetched bin overlaps */
    assert(q.prefetched==1);
    now+=70;counters[1]++;poll();           /* prefetched bin done after 70 */
    assert(q.prefetched==2);
    now+=130;counters[0]++;poll();          /* first render done after 200 */
    assert(class_of(0xB0,0)->bin_us==30 && class_of(0xB0,0)->exec_us==200 && class_of(0xB0,0)->work==0x80);
    assert(q.engine.phase==V3D_CL_RENDER);
    now+=25;counters[0]++;poll();
    assert(class_of(0xB1,0)->prebin_us==70 && class_of(0xB1,0)->bin_us==0 && class_of(0xB1,0)->exec_us==25);
    /* 7. Wrap the ring many times: no stale conflict survives a recycled slot,
     * the trace keeps the newest jobs in order and class counts stay exact. */
    reset();
    uint64_t gate=0;
    for(unsigned i=0;i<2560;i++){
        uint32_t own[2]={100+i%5000,9000};  /* 9000 is common to all */
        admit(i&1,0xD0+(i&1),0,0,own,2);
        if(q.count==V3D_JOB_QUEUE_CAPACITY || i==2559)
            while(q.count){now+=3;counters[0]++;counters[2]++;poll();}
        gate=s->pub.gate_us[0][V3D_JS_SPECIFIC]+s->pub.gate_us[1][V3D_JS_SPECIFIC];
    }
    assert(!gate && s->pub.retired[0]==1280 && s->pub.retired[1]==1280 && s->pub.common_bos==1);
    assert(class_of(0xD0,0)->n==1280 && class_of(0xD1,1)->n==1280);
    assert(s->pub.trace_count==V3D_JS_TRACE);
    for(unsigned i=0;i<V3D_JS_TRACE;i++)
        assert(s->pub.trace[(s->pub.trace_head+i)%V3D_JS_TRACE].ticket==2560-V3D_JS_TRACE+1+i);
    /* 8. More distinct classes than slots: the least recently retired is replaced
     * and ids never repeat, so a reader can detect replacement. */
    for(unsigned i=0;i<V3D_JS_CLASSES+10;i++){
        admit(0,0x1000+i,0,0,0,0);now+=1;counters[0]++;poll();
    }
    unsigned used=0;uint32_t max_id=0;
    for(unsigned i=0;i<V3D_JS_CLASSES;i++){used+=s->pub.cls[i].used;if(s->pub.cls[i].id>max_id)max_id=s->pub.cls[i].id;}
    assert(used==V3D_JS_CLASSES && max_id==s->pub.next_class && !class_of(0xD0,0) && class_of(0x1000+V3D_JS_CLASSES+9,0));
    /* 9. Formatters never write past any capacity and fail closed when truncated. */
    static char out[32768];
    for(int part=0;part<2;part++)for(int cap=0;cap<2000;cap+=7){
        memset(out,0x5a,sizeof out);
        int k=part?v3d_js_json_trace(&s->pub,out+8,cap):v3d_js_json_summary(&s->pub,out+8,cap);
        assert(k==-1);
        for(int j=0;j<8;j++)assert(out[j]==0x5a);
        for(unsigned j=8+(unsigned)cap;j<sizeof out;j++)assert(out[j]==0x5a);
    }
    int k=v3d_js_json_summary(&s->pub,out,16384-512);assert(k>0 && out[k]==0 && out[k-1]=='\n');
    fputs(out,stdout);
    k=v3d_js_json_trace(&s->pub,out,16384-512);assert(k>0 && out[k]==0);
    fputs(out,stdout);
    free(s);
    return 0;
}
