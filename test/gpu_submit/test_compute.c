/* GPL-2.0-or-later. Actual shared GPU state machine, deterministic DMA/cache model. */
#include "v3d_cl_engine.h"
#include "gpu_submit_check.h"
#include <assert.h>
#include <stdio.h>
static uint64_t now;
static uint32_t counts[3];
static int clean_ready[2],clean_starts[2],kicked,aborted,dma_live,fault,immediate_clean,services;
static uint64_t clock_us(void){return now;}
static uint32_t counter(int kind){return counts[kind];}
static void kick(const struct v3d_submit_cl *s,int bin){(void)s;(void)bin;dma_live=1;}
static void compute(const struct v3d_submit_csd *s){assert(s->cfg[0]);kicked++;dma_live=1;}
static int service(void){services++;return fault;}
static void abort_gpu(int error){assert(error<0);aborted++;dma_live=0;}
static void clean_start(int l2){clean_starts[l2]++;clean_ready[l2]=immediate_clean;}
static int clean_done(int l2){return clean_ready[l2];}
static const struct v3d_cl_io io={.now_us=clock_us,.counter=counter,.kick=kick,.service=service,.abort=abort_gpu,.compute=compute,.clean_start=clean_start,.clean_done=clean_done};
static int range(void *p,uint32_t a,uint64_t n){(void)p;return a>=0x1000&&a<0x3000&&n<=0x3000-a;}
static int handle(void *p,uint32_t h){(void)p;return h==1||h==2;}
int main(void){
    struct v3d_cl_engine e={.io=&io};struct v3d_submit_csd job={{1u<<16,1u<<16,1u<<16}};
    struct v3d_submit_cl cl={.rcl_start=0x1000,.rcl_end=0x1100};uint64_t ticket,other;
    assert(!v3d_csd_start(&e,&job,100,&ticket)&&ticket==1&&kicked==1);
    for(unsigned i=0;i<10;i++)v3d_cl_poll(&e);
    counts[0]++;counts[1]++;v3d_cl_poll(&e);assert(v3d_cl_status(&e,ticket)==1);
    assert(v3d_cl_start(&e,&cl,100,&other)==-11);
    counts[2]++;v3d_cl_poll(&e);assert(e.phase==V3D_CL_TMU_CLEAN&&clean_starts[0]==1);
    for(unsigned i=0;i<10;i++)v3d_cl_poll(&e);assert(v3d_cl_status(&e,ticket)==1);
    clean_ready[0]=1;v3d_cl_poll(&e);assert(e.phase==V3D_CL_L2_CLEAN&&clean_starts[1]==1);
    assert(v3d_csd_start(&e,&job,100,&other)==-11);
    clean_ready[1]=1;v3d_cl_poll(&e);assert(!v3d_cl_status(&e,ticket));dma_live=0;
    assert(!v3d_cl_start(&e,&cl,100,&other)&&other==2);counts[0]++;v3d_cl_poll(&e);assert(!v3d_cl_status(&e,other));
    // Compute counter wrap; a completed dispatch still cannot bypass cache cleanup.
    counts[2]=255;assert(!v3d_csd_start(&e,&job,100,&ticket));counts[2]=0;v3d_cl_poll(&e);
    now+=100;v3d_cl_poll(&e);assert(aborted==1&&!dma_live&&v3d_cl_status(&e,ticket)==-1);
    assert(!v3d_cl_status(&e,other));
    // CL shader stores use the same ordered cache-clean fence semantics.
    e=(struct v3d_cl_engine){.io=&io};cl.flags=V3D_SUBMIT_CL_FLUSH_CACHE;
    assert(!v3d_cl_start(&e,&cl,100,&ticket));counts[0]++;v3d_cl_poll(&e);
    assert(e.phase==V3D_CL_TMU_CLEAN);clean_ready[0]=1;v3d_cl_poll(&e);clean_ready[1]=1;v3d_cl_poll(&e);assert(!v3d_cl_status(&e,ticket));
    e=(struct v3d_cl_engine){.io=&io};assert(!v3d_csd_start(&e,&job,100,&ticket));fault=-2;v3d_cl_poll(&e);assert(aborted==2&&!dma_live&&v3d_cl_status(&e,ticket)==-2);
    // Ready cleanup transitions retire together; pending hardware never spins.
    fault=0;immediate_clean=1;e=(struct v3d_cl_engine){.io=&io};
    assert(!v3d_csd_start(&e,&job,100,&ticket));
    int before=services;v3d_cl_poll_ready(&e);
    assert(services==before+1 && e.phase==V3D_CL_COMPUTE && !e.completed);
    counts[2]++;before=services;v3d_cl_poll_ready(&e);
    assert(services==before+3 && e.phase==V3D_CL_IDLE && !v3d_cl_status(&e,ticket));
    // A delayed L2 clean still gates fence visibility and fault recovery.
    immediate_clean=0;assert(!v3d_csd_start(&e,&job,100,&ticket));
    counts[2]++;before=services;v3d_cl_poll_ready(&e);
    assert(services==before+2 && e.phase==V3D_CL_TMU_CLEAN && v3d_cl_status(&e,ticket)==1);
    clean_ready[0]=1;v3d_cl_poll_ready(&e);
    assert(e.phase==V3D_CL_L2_CLEAN && v3d_cl_status(&e,ticket)==1);
    clean_ready[1]=1;v3d_cl_poll_ready(&e);assert(!v3d_cl_status(&e,ticket));
    assert(!v3d_csd_start(&e,&job,100,&ticket));fault=-2;v3d_cl_poll_ready(&e);
    assert(aborted==3 && !dma_live && v3d_cl_status(&e,ticket)==-2);
    uint32_t hs[]={1,2};uint64_t base=(uintptr_t)hs;
    struct pin_v3d_submit_csd s={.cfg={1u<<16,1u<<16,1u<<16,64|(1u<<8)|(3u<<12),3,0x1007,0x1800},.bo_handles=base,.bo_handle_count=2};
#define CHECK() gpu_csd_check(&s,NULL,range,handle,base,sizeof(hs),16)
    assert(!CHECK());s.cfg[4]=4;assert(CHECK()==PIN_E_INVAL);s.cfg[4]=3;
    s.cfg[0]=0;assert(CHECK()==PIN_E_INVAL);s.cfg[0]=1u<<16;
    s.cfg[3]|=1u<<26;assert(CHECK()==PIN_E_INVAL);s.cfg[3]&=~(1u<<26);
    s.cfg[5]=0x3000;assert(CHECK()==PIN_E_ACCES);s.cfg[5]=0x1007;
    s.cfg[6]++;assert(CHECK()==PIN_E_INVAL);s.cfg[6]--;
    hs[1]=3;assert(CHECK()==PIN_E_BADF);hs[1]=2;
    s.bo_handle_count=0;assert(CHECK()==PIN_E_INVAL);s.bo_handle_count=2;
    s.bo_handles=base+4;assert(CHECK()==PIN_E_INVAL);s.bo_handles=base;
    s.flags=1;assert(CHECK()==PIN_E_INVAL);s.flags=0;
    s.coef[0]=1;assert(CHECK()==PIN_E_INVAL);
    puts("Compute GPU PASS: ownership, register bounds, shared CL/CSD ordering, real completion counters, cache visibility, faults and quiesce-before-free");
}
