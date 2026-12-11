/* GPL-2.0-or-later. Production FIFO/engine with delayed DMA/cache completion. */
#include "v3d_job_queue.h"
#include <assert.h>
#include <stdio.h>
static uint64_t now;
static uint32_t counters[3],last_address;
static int clean[2],fault,aborted,kicks,retired,begun;
static uint64_t clock_us(void){return now;}
static uint32_t counter(int kind){return counters[kind];}
static int service(void){return fault;}
static void abort_gpu(int error){assert(error<0);aborted++;}
static void kick(const struct v3d_submit_cl *s,int bin){(void)bin;last_address=s->rcl_start;kicks++;}
static void compute(const struct v3d_submit_csd *s){last_address=s->cfg[5];kicks++;}
static void clean_start(int l2){clean[l2]=0;}
static int clean_done(int l2){return clean[l2];}
static void begin(void){begun++;}
static void retire(void){retired++;assert(begun==retired);}
static const struct v3d_cl_io io={.now_us=clock_us,.counter=counter,.kick=kick,
    .service=service,.abort=abort_gpu,.compute=compute,.clean_start=clean_start,.clean_done=clean_done};
static struct v3d_job_queue fresh(void){return (struct v3d_job_queue){.engine={.io=&io},.begin=begin,.retired=retire};}
int main(void){
    struct v3d_job_queue q=fresh();
    struct v3d_submit_cl cl={.rcl_start=0x1000,.rcl_end=0x1100,.flags=V3D_SUBMIT_CL_FLUSH_CACHE};
    struct v3d_submit_csd csd={{0,0,0,0,0,0x2000,0}};
    uint64_t a,b,c,t=999;
    assert(!v3d_queue_admit(&q,&cl,0,100,&a)&&a==1);
    assert(!v3d_queue_admit(&q,&csd,1,100,&b)&&b==2);
    cl.flags=0;cl.rcl_start=0x3000;cl.rcl_end=0x3100;
    assert(!v3d_queue_admit(&q,&cl,0,100,&c)&&c==3);
    csd.cfg[5]=0xbad;cl.rcl_start=0xbad; // caller storage may disappear after admission
    assert(q.count==3 && q.engine.issued==1 && kicks==1);
    counters[0]++;v3d_queue_poll(&q);assert(q.engine.phase==V3D_CL_TMU_CLEAN && kicks==1);
    clean[0]=1;v3d_queue_poll(&q);assert(q.engine.phase==V3D_CL_L2_CLEAN && kicks==1);
    assert(v3d_queue_status(&q,a)==1 && v3d_queue_status(&q,b)==1);
    clean[1]=1;v3d_queue_poll(&q);
    assert(!v3d_queue_status(&q,a) && q.count==2 && last_address==0x2000 && retired==1);
    now=90; // waiting in the FIFO did not consume the next job's execution deadline
    counters[2]++;v3d_queue_poll(&q);clean[0]=1;v3d_queue_poll(&q);
    clean[1]=1;v3d_queue_poll(&q);
    assert(!v3d_queue_status(&q,b) && q.count==1 && last_address==0x3000);
    counters[0]++;v3d_queue_poll(&q);assert(!q.count && !v3d_queue_status(&q,c));
    assert(v3d_queue_status(&q,0)<0 && v3d_queue_status(&q,4)<0);
    // Fill exactly, backpressure without overwriting live entries; wrap repeatedly.
    cl.rcl_start=0x1000;
    for(unsigned round=0;round<20;round++){
        for(unsigned i=0;i<V3D_JOB_QUEUE_CAPACITY;i++)assert(!v3d_queue_admit(&q,&cl,0,100,&t));
        uint64_t issued=q.issued;unsigned head=q.head;t=999;
        assert(v3d_queue_admit(&q,&cl,0,100,&t)==-11 && t==999 && q.issued==issued && q.head==head);
        for(unsigned i=0;i<V3D_JOB_QUEUE_CAPACITY;i++){counters[0]++;v3d_queue_poll(&q);}
        assert(!q.count && q.engine.completed==issued && begun==retired && q.peak==V3D_JOB_QUEUE_CAPACITY);
    }
    // A failure quiesces active DMA, never kicks queued jobs or completes their fences.
    assert(!v3d_queue_admit(&q,&cl,0,100,&a));
    assert(!v3d_queue_admit(&q,&cl,0,100,&b));int before=kicks;
    fault=-2;v3d_queue_poll(&q);
    assert(aborted==1 && kicks==before && v3d_queue_status(&q,a)==-2 && v3d_queue_status(&q,b)==-2);
    assert(!v3d_queue_status(&q,a-1) && v3d_queue_admit(&q,&cl,0,100,&t)==-2);
    fault=0;begun=retired=0;q=fresh();
    assert(!v3d_queue_admit(&q,&cl,0,100,&a));now+=100;v3d_queue_poll(&q);
    assert(aborted==2 && v3d_queue_status(&q,a)==-1);
    q=fresh();q.issued=q.engine.issued=q.engine.completed=UINT64_MAX;
    assert(v3d_queue_admit(&q,&cl,0,100,&t)==-12 && !q.count);
    struct v3d_cl_io limited=io;limited.clean_start=0;q=fresh();q.engine.io=&limited;
    assert(v3d_queue_admit(&q,&csd,1,100,&t)==-10 && !q.issued);
    cl.flags=V3D_SUBMIT_CL_FLUSH_CACHE;
    assert(v3d_queue_admit(&q,&cl,0,100,&t)==-10 && !q.issued);
    puts("GPU FIFO PASS: copied CL/CSD jobs, FIFO/cache dependencies, partial fences, backpressure, ring wrap, timeout/fault quiesce and overflow");
}
