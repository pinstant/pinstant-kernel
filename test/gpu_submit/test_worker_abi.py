"""Exercise actual ABI submit/poll bodies with two owners and delayed hardware."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
source=(root/'src/kernel/abi.c').read_text()
body=source[source.index('static int gpu_owned_range('):source.index('// ------------------------------------------------------------ display ---')]
prefix=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
// (agent D) a game running on under the dashboard (liverun.c) is not part of this test: never one
#define liverun_is(p) 0
#define liverun_can(p) 0
#define liverun_wanted(p) 0
#define liverun_game() 0
#define liverun_poll(p) 0
#define liverun_present(p, pl, n, nowait) 0
#define liverun_quit(g, ms) 0
#define liverun_to_front(p) (&(p)->ctx)
#define liverun_request(p) ((void)(p))
#define liverun_enter(p) ((void)(p))
#define liverun_drop(p) ((void)(p))
#define liverun_pump(p) ((void)(p))
#define liverun_yield(p) ((void)(p))
#define liverun_gpu_gate(p) ((void)(p))
#define liverun_gpu_done(p) ((void)(p))
#define liverun_wait_flip(p) ((void)(p))
#define liverun_sleep_until(p, t) ((void)(p))
#define liverun_front_built() ((void)0)
#define liverun_front_wait() ((void)0)
#include "pin_abi.h"
#include "gpu_submit_check.h"
#include "v3d.h"
#define SLOT_COUNT 2
#define PROG_MAX_BOS 2
struct prog_bo {uint32_t handle;struct v3d_bo bo;uint64_t gpu_ticket;};
struct prog {struct prog_bo *bos;uint64_t base,size;int slot;int64_t fence_submitted,fence_done;};
static struct prog *active;
static struct prog *P(void){return active;}
static struct prog_bo *bo_get(struct prog *p,uint32_t h){
 return h && h<=PROG_MAX_BOS && p->bos[h-1].handle==h?&p->bos[h-1]:0;
}
#define L_GRES ((void*)1)
static int locked;
static uint64_t spin_lock_irqsave(void *p){assert(p==L_GRES && !locked);locked=1;return 0;}
static void spin_unlock_irqrestore(void *p,uint64_t f){(void)f;assert(p==L_GRES && locked);locked=0;}
static void feed(void){}
static uint64_t issued=40,done=40;
static int gpu_busy;
static const uint32_t *seen_handles;static uint32_t seen_count;
int v3d_submit_cl_async_bos(const struct v3d_submit_cl *s,uint32_t ms,uint64_t *t,const uint32_t *h,uint32_t n){
 assert(locked && (s->rcl_start==0x1100 || s->rcl_start==0x9100) && ms==2000);
 seen_handles=h;seen_count=n;
 if(gpu_busy || issued-done==V3D_JOB_QUEUE_CAPACITY)return -11;
 *t=++issued;return 0;
}
int v3d_submit_csd_async_bos(const struct v3d_submit_csd *s,uint32_t ms,uint64_t *t,const uint32_t *h,uint32_t n){
 assert(locked && s->cfg[5]==0x1007 && ms==2000);
 seen_handles=h;seen_count=n;
 if(gpu_busy || issued-done==V3D_JOB_QUEUE_CAPACITY)return -11;
 *t=++issued;return 0;
}
static int bo_waits;
int v3d_wait_ticket(uint64_t t,uint64_t us){
 assert(t && t<=issued);
 if(!locked)bo_waits++; /* only WAIT_BO waits outside the resource lock */
 if(us==UINT64_MAX)done=t;
 return t<=done?0:1;
}
void v3d_wait_idle(void){assert(locked);done=issued;gpu_busy=0;}
void v3d_poll(void){assert(locked);if(done<issued)done++;gpu_busy=0;}
static uint64_t drain_notes;
uint64_t v3d_clock_us(void){assert(!locked);return 5;}
void v3d_note_chain(uint32_t bos){(void)bos;assert(0);} /* no chained list in this fixture */
void v3d_note_drain(int kind,uint64_t us){assert(!locked && (kind==1 || kind==2) && !us);drain_notes+=kind==1;}
'''
test=r'''
int main(void){
 uint32_t handles[]={1};
 struct prog_bo bos[2][2]={{{.handle=1,.bo={.offset=0x1000,.size=4096}}},
                           {{.handle=1,.bo={.offset=0x9000,.size=4096}}}};
 struct prog p[2]={{.bos=bos[0],.slot=0,.base=(uintptr_t)handles,.size=sizeof(handles)},
                  {.bos=bos[1],.slot=1,.base=(uintptr_t)handles,.size=sizeof(handles)}};
 struct pin_v3d_submit_cl s={.bcl_start=0x1000,.bcl_end=0x1050,.rcl_start=0x1100,.rcl_end=0x1200,
                            .bo_handles=(uintptr_t)handles,.bo_handle_count=1};
 active=&p[1]; // the worker must never borrow the global foreground's resources.
 assert(abi_gpu_submit_worker(&p[0],&s)==1 && p[0].fence_done==0 && p[1].fence_submitted==0);
 assert(seen_handles==handles && seen_count==1); // diagnostics see the validated owner list only
 assert(abi_gpu_poll_worker(&p[0],1)==PIN_E_TIMEDOUT);
 assert(abi_gpu_submit_worker(&p[0],&s)==2 && issued==42 && p[0].fence_done==0);
 assert(abi_gpu_poll_worker(&p[1],1)==PIN_E_INVAL);
 s.bcl_start=0x9000;s.bcl_end=0x9050;s.rcl_start=0x9100;s.rcl_end=0x9200;
 assert(abi_gpu_submit_worker(&p[1],&s)==1 && issued==43);
 s.bcl_start=0x1000;s.bcl_end=0x1050;s.rcl_start=0x1100;s.rcl_end=0x1200;
 done=41;assert(abi_gpu_poll_worker(&p[0],1)==0 && p[0].fence_done==1);
 assert(abi_gpu_poll_worker(&p[0],1)==0 && abi_gpu_poll_worker(&p[0],2)==PIN_E_TIMEDOUT);
 done=42;assert(abi_gpu_poll_worker(&p[0],2)==0);
 assert(abi_gpu_poll_worker(&p[1],1)==PIN_E_TIMEDOUT);
 done=43;assert(!abi_gpu_poll_worker(&p[1],1));
 gpu_busy=1;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_AGAIN && issued==43);gpu_busy=0;
 handles[0]=2;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_BADF);handles[0]=1;
 s.rcl_start=0x9100;s.rcl_end=0x9200;
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES);
 assert(!locked && p[0].fence_submitted==2 && issued==43);
 s.rcl_start=0x1100;s.rcl_end=0x1200;
 for(int i=0;i<V3D_JOB_QUEUE_CAPACITY;i++)assert(abi_gpu_submit_worker(&p[0],&s)==3+i);
 uint64_t before=issued;
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_AGAIN && issued==before);
 done=44;assert(!abi_gpu_poll_worker(&p[0],3));
 assert(abi_gpu_submit_worker(&p[0],&s)==35 && issued==before+1);
 assert(!abi_gpu_poll_worker(&p[0],3)); // cached completion survives ring-entry reuse
 done=issued;assert(!abi_gpu_poll_worker(&p[0],35));
 struct {struct pin_v3d_submit_csd csd;uint32_t handles[2];} app={
  .csd={.cfg={1u<<16,1u<<16,1u<<16,64|(1u<<8)|(3u<<12),3,0x1007,0x1800},.bo_handle_count=1},.handles={1}};
 app.csd.bo_handles=(uintptr_t)app.handles;p[0].base=(uintptr_t)&app;p[0].size=sizeof(app);active=&p[0];
 assert(a_gpu_submit_csd(NULL)==PIN_E_INVAL);
 assert(a_gpu_submit_csd(&app.csd)==36 && p[0].fence_done==35);
 assert(seen_handles==app.handles && seen_count==1);
 assert(abi_gpu_poll_worker(&p[0],36)==PIN_E_TIMEDOUT);
 s.rcl_start=0x1100;s.rcl_end=0x1200;s.bo_handles=(uintptr_t)app.handles;
 assert(abi_gpu_submit_worker(&p[0],&s)==37);
 done=issued-1;assert(!abi_gpu_poll_worker(&p[0],36));
 assert(abi_gpu_poll_worker(&p[0],37)==PIN_E_TIMEDOUT);
 done=issued;assert(!abi_gpu_poll_worker(&p[0],37));
 app.csd.cfg[5]=0x9007;assert(a_gpu_submit_csd(&app.csd)==PIN_E_ACCES);
 app.csd.cfg[5]=0x1007;active=&p[1];
 assert(abi_gpu_submit_csd_worker(&p[0],NULL)==PIN_E_INVAL);
 gpu_busy=1;before=issued;
 assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==PIN_E_AGAIN && issued==before && p[0].fence_submitted==37);
 gpu_busy=0;
 assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==38 && p[1].fence_submitted==1);
 assert(abi_gpu_poll_worker(&p[0],38)==PIN_E_TIMEDOUT);
 assert(abi_gpu_submit_csd_worker(&p[1],&app.csd)==PIN_E_INVAL);
 app.csd.cfg[5]=0x9007;assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==PIN_E_ACCES);app.csd.cfg[5]=0x1007;
 done=issued;assert(!abi_gpu_poll_worker(&p[0],38));
 for(int i=0;i<V3D_JOB_QUEUE_CAPACITY;i++)assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==39+i);
 before=issued;assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==PIN_E_AGAIN && issued==before);
 done=issued;assert(!abi_gpu_poll_worker(&p[0],70));
 assert(p[1].fence_submitted==1 && !locked);
 // WAIT_BO follows DRM: only the newest job naming that BO, never the whole FIFO.
 active=&p[0];assert(a_gpu_wait_bo(2,0)==PIN_E_BADF && !drain_notes && !bo_waits);
 assert(bos[0][0].gpu_ticket==issued && !a_gpu_wait_bo(1,0) && bo_waits==1 && drain_notes==1);
 bos[0][1]=(struct prog_bo){.handle=2,.bo={.offset=0x5000,.size=4096}};
 assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==71);            // names BO 1 only
 uint64_t first=issued;
 app.handles[0]=2;assert(abi_gpu_submit_csd_worker(&p[0],&app.csd)==72);  // names BO 2 only
 app.handles[0]=1;
 assert(bos[0][0].gpu_ticket==first && bos[0][1].gpu_ticket==first+1);
 assert(a_gpu_wait_bo(1,0)==PIN_E_TIMEDOUT && a_gpu_wait_bo(2,0)==PIN_E_TIMEDOUT);
 done=first; // BO 1's last user finished while a later, unrelated job is still queued
 assert(!a_gpu_wait_bo(1,0) && a_gpu_wait_bo(2,0)==PIN_E_TIMEDOUT && !locked);
 assert(!a_gpu_wait_bo(2,UINT64_MAX) && done==issued);
 active=&p[1];assert(a_gpu_wait_bo(2,0)==PIN_E_BADF);              // another owner's handle
 assert(bos[1][0].gpu_ticket && !a_gpu_wait_bo(1,0));              // its own BO, long complete
 puts("Worker GPU ABI PASS: queued mixed submissions, owner-isolated partial fences, bounded ring reuse, backpressure and invalid handles/ranges");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c=Path(tmp)/'test.c';exe=Path(tmp)/'test';c.write_text(prefix+body+test)
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function',
                    '-O1','-g','-fno-pie','-no-pie','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
