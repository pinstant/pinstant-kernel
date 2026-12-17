"""Chained binner lists through the production ABI submit, BO and pool code."""
from pathlib import Path
import re,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
abi=(root/'src/kernel/abi.c').read_text()
gpu=(root/'src/kernel/v3d.c').read_text()
pool_functions=gpu[gpu.index('int v3d_bo_create('):gpu.index('int v3d_up(void)')]
lookup=abi[abi.index('static struct prog_bo *bo_get('):abi.index('static int a_gpu_get_param(')]
allocate=abi[abi.index('static int raw_gpu_bo_create('):abi.index('static int a_gpu_bo_create(')]
release=abi[abi.index('static int raw_gpu_bo_free('):abi.index('static int a_gpu_bo_free(')]
submit=abi[abi.index('static int gpu_owned_range('):abi.index('// ------------------------------------------------------------ display ---')]
# Discoverable exactly like bin overlap: reported only while the GPU is up.
assert 'case PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL: *v = (uint64_t)v3d_up(); return 0;' in abi
prefix=r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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
#define USE_VDEC 0
#define SLOT_COUNT 2
#define PROG_MAX_BOS 8
#define POOL_BYTES (1u<<20)
#define liverun_forget_frame(p) ((void)(p))
struct prog_bo {uint32_t handle, flags; struct v3d_bo bo; uint64_t gpu_ticket; uint32_t scanned;};
static int flips_queued,settles;
static int hvs_flip_queued(void){if(flips_queued){flips_queued--;settles++;return 1;}return 0;}
struct prog {struct prog_bo *bos;uint32_t next_bo,n_planes;struct pin_plane planes[4];
             uint64_t base,size;int slot;int64_t fence_submitted,fence_done;};
static struct prog *active,*display_owner;
static struct prog *P(void){return active;}
static int scrsave_covers(struct prog *p){(void)p;return 0;}
static int guest_owns_window(struct prog *p){(void)p;return 0;}
static int guest_present(struct prog *p,int a,int b,int c,int d){(void)p;(void)a;(void)b;(void)c;(void)d;return 0;}
static void release_main_display(struct prog *p){(void)p;}
static int show_set(struct prog *p,int nowait){(void)p;(void)nowait;return 0;}
static int width=1920,height=1080;
static void zero(void *p,uint32_t n){memset(p,0,n);}
int v3d_up(void){return 1;}
#define L_GRES ((void*)1)
static int locked;
static uint64_t spin_lock_irqsave(void *p){assert(p==L_GRES && !locked);locked=1;return 0;}
static void spin_unlock_irqrestore(void *p,uint64_t f){(void)f;assert(p==L_GRES && locked);locked=0;}
static void feed(void){}
static uint64_t issued=10,done=10,drains;
static struct v3d_submit_cl last;
int v3d_submit_cl_async_bos(const struct v3d_submit_cl *s,uint32_t ms,uint64_t *t,const uint32_t *h,uint32_t n){
 (void)h;(void)n;assert(locked && ms==2000);
 if(issued-done==V3D_JOB_QUEUE_CAPACITY)return -11;
 last=*s;*t=++issued;return 0;
}
int v3d_submit_csd_async_bos(const struct v3d_submit_csd *s,uint32_t ms,uint64_t *t,const uint32_t *h,uint32_t n){
 (void)s;(void)ms;(void)t;(void)h;(void)n;return -10;
}
int v3d_wait_ticket(uint64_t t,uint64_t us){assert(t && t<=issued);if(us==UINT64_MAX)done=t;return t<=done?0:1;}
/* The production pool free calls this before the range can be reused. */
void v3d_wait_idle(void){assert(locked);drains++;done=issued;}
void v3d_poll(void){assert(locked);if(done<issued)done++;}
uint64_t v3d_clock_us(void){return 5;}
static uint32_t chain_notes,chain_bos;
void v3d_note_chain(uint32_t bos){assert(locked && bos>=2);chain_notes++;chain_bos=bos;}
void v3d_note_drain(int kind,uint64_t us){(void)kind;(void)us;}
"""
prefix+=r'''#include "v3d_pool.h"
#define MAX_FREE V3D_ARENA_MAX_FREE(POOL_BYTES)
static uint8_t pool[POOL_BYTES] __attribute__((aligned(4096)));
static uint32_t free_off[MAX_FREE],free_len[MAX_FREE];
/* One arena of POOL_BYTES; the second is empty here (test_pool_arenas.c covers two). */
static struct v3d_arena arenas[V3D_POOL_ARENAS]={{pool,POOL_BYTES,0,0,0,MAX_FREE,free_off,free_len,0}};
static uint32_t pool_peak;
uint32_t v3d_pool_used(void){return v3d_pool_total(arenas,V3D_POOL_ARENAS,1);}
#define pool_used (arenas[0].used)
#define pool_top (arenas[0].top)
#define nfree (arenas[0].nfree)
'''
test=r"""
static uint8_t *emit(uint8_t *p,unsigned op,uint32_t address){
 unsigned n=gpu_v42_packet_bytes[op];assert(n);
 *p=op;memset(p+1,0,n-1);
 if(op==16 || op==17){p[1]=address;p[2]=address>>8;p[3]=address>>16;p[4]=address>>24;}
 return p+n;
}
static struct pin_bo make(struct prog *p,uint32_t size){
 struct pin_bo o;active=p;locked=1;assert(!raw_gpu_bo_create(size,0,&o));locked=0;return o;
}
static int drop(struct prog *p,uint32_t h){active=p;locked=1;int r=raw_gpu_bo_free(h);locked=0;return r;}
int main(void){
 uint32_t handles[]={1};
 struct prog p[2]={{.slot=0,.base=(uintptr_t)handles,.size=sizeof(handles)},
                  {.slot=1,.base=(uintptr_t)handles,.size=sizeof(handles)}};
 for(unsigned i=0;i<2;i++){p[i].bos=calloc(PROG_MAX_BOS,sizeof *p[i].bos);assert(p[i].bos);}
 struct pin_bo rcl=make(&p[0],4096),a=make(&p[0],4096),b=make(&p[0],8192),c=make(&p[0],4096);
 struct pin_bo foreign=make(&p[1],4096);
 assert(rcl.handle==1 && a.handle==2 && b.handle==3 && c.handle==4);
 struct pin_v3d_submit_cl s={.rcl_start=rcl.offset,.rcl_end=rcl.offset+64,
                            .bo_handles=(uintptr_t)handles,.bo_handle_count=1};
 assert(PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL==0x1004);

 // A -> B -> C exactly as Mesa chains: state and draws, BRANCH, more draws.
 uint8_t *w=a.map;
 w=emit(w,120,0);w=emit(w,6,0);w=emit(w,107,0);w=emit(w,64,0);w=emit(w,32,0);
 uint8_t *branch_a=w;w=emit(w,16,b.offset);
 w=b.map;for(int i=0;i<300;i++){w=emit(w,64,0);w=emit(w,36,0);}
 uint8_t *branch_b=w;w=emit(w,16,c.offset);
 w=c.map;w=emit(w,96,0);w=emit(w,38,0);w=emit(w,4,0);
 uint32_t end=c.offset+(uint32_t)(w-(uint8_t *)c.map);
 s.bcl_start=a.offset;s.bcl_end=end;
 assert(abi_gpu_submit_worker(&p[0],&s)==1 && issued==11 && !locked);
 assert(last.bcl_start==a.offset && last.bcl_end==end);           // hardware gets the caller's endpoints
 assert(chain_notes==1 && chain_bos==3);                           // diagnostics: one chained job through three BOs
 // Every BO the chain passed through carries the job, listed or not.
 for(unsigned i=0;i<4;i++)assert(p[0].bos[i].gpu_ticket==11);
 active=&p[0];assert(a_gpu_wait_bo(b.handle,0)==PIN_E_TIMEDOUT && a_gpu_wait_bo(c.handle,0)==PIN_E_TIMEDOUT);
 // Freeing a chained BO before completion drains the queue first (production pool code).
 uint64_t before=drains;assert(done==10);
 assert(!drop(&p[0],c.handle) && drains==before+1 && done==issued);
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES && issued==11); // its target is no longer owned
 c=make(&p[0],4096);
 w=c.map;w=emit(w,96,0);w=emit(w,38,0);w=emit(w,4,0);
 emit(branch_b,16,c.offset);end=c.offset+(uint32_t)(w-(uint8_t *)c.map);s.bcl_end=end;
 assert(abi_gpu_submit_worker(&p[0],&s)==2);

 // The end may sit in a lower-addressed BO than the start.
 w=b.map;w=emit(w,6,0);w=emit(w,16,a.offset);
 w=a.map;w=emit(w,32,0);uint32_t low_end=a.offset+10;
 s.bcl_start=b.offset;s.bcl_end=low_end;assert(low_end<s.bcl_start);
 assert(abi_gpu_submit_worker(&p[0],&s)==3);
 s.bcl_end=low_end-1;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);   // end inside a packet
 s.bcl_end=low_end;

 // Branch outside any owned BO, then into another owner's BO.
 emit((uint8_t *)b.map+1,16,b.offset+(1u<<19));
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES);
 emit((uint8_t *)b.map+1,16,foreign.offset);
 w=foreign.map;w=emit(w,16,a.offset);
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES);
 s.bcl_start=foreign.offset;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES); // foreign start
 s.bcl_start=b.offset;

 // A cycle never reaches the end; the walk is bounded and refuses it.
 emit((uint8_t *)b.map+1,16,c.offset);emit(c.map,16,b.offset);
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);
 // Too many jumps even without a cycle of identical state: limit is exact.
 {uint32_t n=0;assert(gpu_bcl_chain_check(&p[0],gpu_owned_span,b.offset,low_end,&n)==PIN_E_INVAL);}

 // HALT / unknown opcode / auto-chained branch are refused; a packet may not run off its BO.
 emit((uint8_t *)b.map+1,16,c.offset);
 w=c.map;*w=0;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);
 *w=127;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);
 *w=15;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);
 emit(c.map,16,a.offset+4096-3);((uint8_t *)a.map)[4096-3]=32;
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_ACCES);
 ((uint8_t *)a.map)[4096-3]=0;

 // One level of sub-list call and return; unmatched or nested ones are refused.
 w=b.map;w=emit(w,6,0);w=emit(w,17,c.offset);w=emit(w,16,a.offset);
 w=c.map;w=emit(w,36,0);uint8_t *ret=w;w=emit(w,18,0);
 assert(abi_gpu_submit_worker(&p[0],&s)==4);
 *ret=17;ret[1]=c.offset;ret[2]=c.offset>>8;ret[3]=c.offset>>16;ret[4]=c.offset>>24;
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);
 emit(c.map,16,a.offset);w=b.map;w=emit(w,18,0);
 assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);

 // Transform-feedback specs carry inline entries.
 w=b.map;*w++=74;*w++=3;memset(w,0xff,6);w+=6;w=emit(w,16,a.offset);
 assert(abi_gpu_submit_worker(&p[0],&s)==5);
 ((uint8_t *)b.map)[1]=4;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL);

 // Single-BO lists keep the old endpoint-only rule and are not walked.
 memset(a.map,0,64);s.bcl_start=a.offset;s.bcl_end=a.offset+64;
 assert(abi_gpu_submit_worker(&p[0],&s)==6);
 s.bcl_start=a.offset+8;s.bcl_end=a.offset;assert(abi_gpu_submit_worker(&p[0],&s)==PIN_E_INVAL); // reversed range is walked: HALT
 assert(p[0].fence_submitted==6 && p[1].fence_submitted==0 && !locked);
 assert(chain_notes==5);                                           // only the five admitted chains; single-BO lists are not counted
 (void)branch_a;
 for(unsigned i=0;i<2;i++)free(p[i].bos);
 puts("GPU chained binner PASS: Mesa-style BRANCH chain, lower end, sub-list, bounds, foreign/unowned/cyclic targets, HALT, BO free drains before reuse");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    c=Path(tmp)/'test.c';exe=Path(tmp)/'test'
    c.write_text(prefix+pool_functions+lookup+allocate+release+submit+test)
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-sign-compare',
                    '-O1','-g','-fno-pie','-no-pie','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
