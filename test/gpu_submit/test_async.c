// Actual CL engine, with deterministic GPU counters and DMA/quiesce fixtures.
#include "v3d_cl_engine.h"
#include <assert.h>
#include <stdio.h>
static uint64_t now;
static uint32_t counters[2];
static int bin_kicks,render_kicks,fault,aborted,dma_live;
static uint64_t clock_us(void) {return now;}
static uint32_t counter(int bin) {return counters[!!bin];}
static void kick(const struct v3d_submit_cl *s,int bin) {
    assert(s->rcl_end>s->rcl_start);dma_live=1;
    if(bin)bin_kicks++;else render_kicks++;
}
static int service(void) {return fault;}
static void abort_gpu(int error) {assert(error<0);aborted++;dma_live=0;}
static const struct v3d_cl_io io={.now_us=clock_us,.counter=counter,.kick=kick,.service=service,.abort=abort_gpu};
int main(void) {
    struct v3d_cl_engine e={.io=&io};
    struct v3d_submit_cl job={.bcl_start=0x1000,.bcl_end=0x1100,.rcl_start=0x2000,.rcl_end=0x2100};
    uint64_t ticket,other;
    assert(v3d_cl_start(&e,&job,100,&ticket)==0 && ticket==1);
    assert(bin_kicks==1 && !render_kicks && !e.completed && dma_live);
    for(int i=0;i<20;i++)v3d_cl_poll(&e);
    assert(v3d_cl_status(&e,ticket)==1 && !render_kicks);
    assert(v3d_cl_start(&e,&job,100,&other)==-11 && e.issued==1);
    counters[1]++;v3d_cl_poll(&e);
    assert(render_kicks==1 && v3d_cl_status(&e,ticket)==1);
    counters[0]++;v3d_cl_poll(&e);
    assert(v3d_cl_status(&e,ticket)==0 && e.phase==V3D_CL_IDLE);
    // Render-only, counter wrap and completion observed after a delayed poll.
    counters[0]=255;job.bcl_end=job.bcl_start;
    assert(v3d_cl_start(&e,&job,100,&other)==0 && other==2);
    now=101;counters[0]=0;v3d_cl_poll(&e);
    assert(v3d_cl_status(&e,other)==0 && bin_kicks==1);
    assert(v3d_cl_status(&e,0)<0 && v3d_cl_status(&e,3)<0);
    // Lost jobs never complete; abort quiesces DMA before the caller can free.
    assert(v3d_cl_start(&e,&job,100,&ticket)==0);
    now+=100;v3d_cl_poll(&e);
    assert(aborted==1 && !dma_live && v3d_cl_status(&e,ticket)==-1);
    assert(v3d_cl_status(&e,other)==0);
    assert(v3d_cl_start(&e,&job,100,&ticket)==-1);
    e=(struct v3d_cl_engine){.io=&io};fault=-2;
    assert(v3d_cl_start(&e,&job,100,&ticket)==0);
    counters[0]++;v3d_cl_poll(&e);
    assert(aborted==2 && !dma_live && !e.completed && v3d_cl_status(&e,ticket)==-2);
    puts("Async GPU engine PASS: admission, real bin/render counters, busy ordering, wrap, deadlines, faults and quiesce-before-free");
}
