"""Exercise actual ABI allocation/free and V3D pool code beyond 4096 handles."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
abi = (root / 'src/kernel/abi.c').read_text()
gpu = (root / 'src/kernel/v3d.c').read_text()
header = (root / 'src/kernel/loader_int.h').read_text()
limit = re.search(r'^#define PROG_MAX_BOS (\d+)', header, re.M)[1]
pool_mb = re.search(r'^#define V3D_POOL_MB\s+(\d+)', gpu, re.M)[1]
lookup = abi[abi.index('static struct prog_bo *bo_get('):abi.index('static int a_gpu_get_param(')]
allocate = abi[abi.index('static int raw_gpu_bo_create('):abi.index('static int a_gpu_bo_create(')]
release = abi[abi.index('static int raw_gpu_bo_free('):abi.index('static int a_gpu_bo_free(')]
pool_functions = gpu[gpu.index('int v3d_bo_create('):gpu.index('int v3d_up(void)')]
prefix = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pin_abi.h"
#include "v3d.h"
#define liverun_forget_frame(p) ((void)(p))
struct prog_bo {uint32_t handle, flags; struct v3d_bo bo; uint64_t gpu_ticket; uint32_t scanned;};
static int flips_queued,settles;
static int hvs_flip_queued(void){if(flips_queued){flips_queued--;settles++;return 1;}return 0;}
struct prog {struct prog_bo *bos;uint32_t next_bo,n_planes;struct pin_plane planes[4];};
static struct prog *active,*display_owner;
static struct prog *P(void){return active;}
static int scrsave_covers(struct prog *p){(void)p;return 0;}
static int guest_owns_window(struct prog *p){(void)p;return 0;}
static int guest_present(struct prog *p,int a,int b,int c,int d){(void)p;(void)a;(void)b;(void)c;(void)d;return 0;}
static void release_main_display(struct prog *p){(void)p;}
static int show_set(struct prog *p,int nowait){(void)p;(void)nowait;return 0;}
static int width=1920,height=1080;
static uint64_t drains;
void v3d_wait_idle(void){drains++;}
int v3d_up(void){return 1;}
static void zero(void *p,uint32_t n){memset(p,0,n);}
'''
prefix += f'\n#define PROG_MAX_BOS {limit}\n#define POOL_BYTES ({pool_mb}u << 20)\n'
prefix += r'''#include "v3d_pool.h"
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
test = r'''
int main(void){
 assert(PROG_MAX_BOS>4096 && MAX_FREE>PROG_MAX_BOS/2);
 struct prog p[2]={0};for(unsigned i=0;i<2;i++){p[i].bos=calloc(PROG_MAX_BOS,sizeof *p[i].bos);assert(p[i].bos);}
 active=&p[0];struct pin_bo out={0};
 assert(raw_gpu_bo_create(0,0,&out)==PIN_E_INVAL);
 assert(raw_gpu_bo_create(0x40000001ull,0,&out)==PIN_E_INVAL);
 for(unsigned i=0;i<PROG_MAX_BOS;i++){
  assert(!raw_gpu_bo_create(1,PIN_BO_SCANOUT,&out));
  assert(out.handle==i+1 && out.size==4096 && out.flags==PIN_BO_SCANOUT && bo_get(active,out.handle));
 }
 assert(raw_gpu_bo_create(1,0,&out)==PIN_E_NOSPC);
 active=&p[1];assert(!bo_get(active,1));assert(raw_gpu_bo_free(1)==PIN_E_BADF);
 // Only a BO that has been on screen waits out a queued (NOWAIT) flip before release.
 active=&p[0];flips_queued=3;assert(!raw_gpu_bo_free(2) && flips_queued==3 && !settles);
 p[0].bos[2].scanned=1;assert(!raw_gpu_bo_free(3) && !flips_queued && settles==3);
 assert(!raw_gpu_bo_create(1,PIN_BO_SCANOUT,&out) && !raw_gpu_bo_create(1,PIN_BO_SCANOUT,&out));
 assert(!p[0].bos[2].scanned);active=&p[1];
 assert(!raw_gpu_bo_create(1,0,&out) && out.handle==1);
 assert(!raw_gpu_bo_free(1));active=&p[0];
 for(unsigned i=1;i<=PROG_MAX_BOS;i+=2)assert(!raw_gpu_bo_free(i));
 assert(nfree==PROG_MAX_BOS/2 && nfree>4096 && pool_peak>=pool_used);
 unsigned next=p[0].next_bo;uint32_t live=pool_used;
 assert(raw_gpu_bo_create(POOL_BYTES,0,&out)==PIN_E_NOMEM);
 assert(p[0].next_bo==next && pool_used==live);
 for(unsigned i=0;i<PROG_MAX_BOS/2;i++)assert(!raw_gpu_bo_create(1,0,&out));
 assert(nfree==0 && raw_gpu_bo_create(1,0,&out)==PIN_E_NOSPC);
 for(unsigned i=1;i<=PROG_MAX_BOS;i++)assert(!raw_gpu_bo_free(i));
 assert(!pool_used && !pool_top && !nfree && drains==PROG_MAX_BOS+PROG_MAX_BOS/2+3);
 for(unsigned i=0;i<2;i++)free(p[i].bos);
 printf("GPU BO capacity PASS: %u live handles, %u fragmented holes, owner isolation, reuse, quota vs memory failure, full reclamation\n",PROG_MAX_BOS,PROG_MAX_BOS/2);
}
'''
with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / 'test.c'
    exe = Path(directory) / 'test'
    source.write_text(prefix + pool_functions + lookup + allocate + release + test)
    subprocess.run(['cc', '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Werror',
        '-Wno-sign-compare', '-fsanitize=address,undefined', '-I' + str(root / 'src/kernel'),
        str(source), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=90)
