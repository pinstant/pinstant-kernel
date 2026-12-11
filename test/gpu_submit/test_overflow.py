"""Run the production overflow service with two independently owned tile lists."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/v3d.c').read_text();a=s.index('static int gpu_service(void)');b=s.index('\nstatic void gpu_compute(',a)
code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "v3d.h"
#include "v3d_regs.h"
#include "v3d_overflow_pool.h"
#include "v3d_activity_stats.h"
#define OVF_CHUNK (512u*1024)
static struct v3d_bo ovf={.offset=0x100000,.size=8u<<20};
static struct v3d_overflow_pool overflow_pool={.bin=-1};
static uint32_t core_status,hub_status,address;static unsigned assigned,acks;
static uint32_t hub_rd(uint32_t reg){assert(reg==V3D_HUB_INT_STS);return hub_status;}
static uint32_t core_rd(uint32_t reg){assert(reg==V3D_CTL_INT_STS);return core_status;}
static void core_wr(uint32_t reg,uint32_t value){
 if(reg==V3D_CTL_INT_CLR){assert(value==INT_OUTOMEM);core_status&=~value;acks++;}
 else if(reg==V3D_PTB_BPOA){assert(value>=ovf.offset && value<ovf.offset+ovf.size);address=value;}
 else {assert(reg==V3D_PTB_BPOS && value==OVF_CHUNK);assigned++;}
}
'''+s[a:b]+r'''
int main(void){
 assert(!v3d_overflow_begin(&overflow_pool,1));
 for(unsigned i=0;i<16;i++){core_status=INT_OUTOMEM;assert(!gpu_service());assert(address==ovf.offset+i*OVF_CHUNK);}
 assert(assigned==16 && overflow_pool.pages[0]==0xffff);
 assert(!v3d_overflow_begin(&overflow_pool,2));
 struct v3d_overflow_pool before=overflow_pool;assert(v3d_overflow_begin(&overflow_pool,3)==-1);assert(!memcmp(&before,&overflow_pool,sizeof before));
 core_status=INT_OUTOMEM;assert(!gpu_service());assert(assigned==16 && overflow_pool.pending && acks==17 && !core_status);
 assert(!gpu_service() && assigned==16); // renderer still owns every page
 assert(!v3d_overflow_retire(&overflow_pool,1));
 assert(!gpu_service() && assigned==17 && !overflow_pool.pending && address==ovf.offset);
 assert(overflow_pool.pages[1]==1 && !overflow_pool.pages[0]);
 assert(!v3d_overflow_begin(&overflow_pool,3));core_status=INT_OUTOMEM;assert(!gpu_service());
 assert(address==ovf.offset+OVF_CHUNK && !(overflow_pool.pages[0]&overflow_pool.pages[1]));
 assert(!v3d_overflow_retire(&overflow_pool,2));assert(!v3d_overflow_retire(&overflow_pool,3));
 for(uint64_t ticket=4;ticket<2004;ticket++){
  assert(!v3d_overflow_begin(&overflow_pool,ticket));core_status=INT_OUTOMEM;assert(!gpu_service());
  assert(!v3d_overflow_retire(&overflow_pool,ticket));
 }
 assert(!overflow_pool.pages[0]&&!overflow_pool.pages[1]);
 hub_status=HUB_INT_MMU_PTI;assert(gpu_service()==-2);hub_status=0;core_status=INT_GMPV;assert(gpu_service()==-2);core_status=INT_OUTOMEM;assert(gpu_service()==-3);
 struct v3d_activity_stats stats={0};v3d_activity_transition(&stats,1,0);v3d_activity_transition(&stats,3,10);
 struct v3d_activity_stats copy=stats;assert(v3d_activity_snapshot(&stats,30)==20&&!memcmp(&stats,&copy,sizeof stats));
 v3d_activity_transition(&stats,2,30);v3d_activity_transition(&stats,0,40);assert(v3d_activity_snapshot(&stats,100)==20);
 puts("GPU overflow/overlap PASS: old render pages retained, full pool stalls next bin without reuse, deferred resume, two-owner isolation, 2000 retire cycles, faults and read-only overlap accounting");
}
'''
with tempfile.TemporaryDirectory() as tmp:
 p=Path(tmp)/'overflow.c';p.write_text(code);exe=p.with_suffix('')
 subprocess.run(['cc','-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fno-pie','-no-pie','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
