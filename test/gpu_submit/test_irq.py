"""Actual IRQ entry: service/ack order, next-job status and post-lock wakeups."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/v3d.c').read_text()
body=s[s.index('void v3d_irq_start(void)'):s.index('int v3d_submit_cl_async(')]
prefix=r'''
#include <stdint.h>
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "v3d.h"
#include "v3d_regs.h"
static int up=1,locked,notified,started,error,retired=1;
static uint64_t gpu_irq_count,gpu_irq_retired;
static uint32_t cs,hs;
static jmp_buf reset;
#define L_GPU ((void*)1)
int v3d_up(void){return up;}
static uint64_t spin_lock_irqsave(void *p){assert(p==L_GPU && !locked);locked=1;return 7;}
static void spin_unlock_irqrestore(void *p,uint64_t f){assert(p==L_GPU && locked && f==7);locked=0;}
static uint32_t core_rd(uint32_t r){assert(locked && r==V3D_CTL_INT_STS);return cs;}
static uint32_t hub_rd(uint32_t r){assert(locked && r==V3D_HUB_INT_STS);return hs;}
static void core_wr(uint32_t r,uint32_t v){assert(locked && r==V3D_CTL_INT_CLR);cs&=~v;}
static void hub_wr(uint32_t r,uint32_t v){assert(locked && r==V3D_HUB_INT_CLR);hs&=~v;}
static int gpu_service(void){
 assert(locked);if(error)return error;
 if(cs&INT_OUTOMEM){cs&=~INT_OUTOMEM;cs|=INT_OUTOMEM;} // next overflow after servicing the first
 return 0;
}
static void gpu_abort(int r){assert(locked && r==error && hs);longjmp(reset,1);}
static int gpu_poll_locked(void){
 assert(locked && !(cs&INT_FLDONE) && !hs);cs|=INT_FRDONE;return retired;
}
static void gpu_notify(int r){assert(!locked);notified+=r;}
void gic_set_target(uint32_t id,uint8_t cores){assert(id==106 && cores==1);started++;}
void gic_enable(uint32_t id,uint8_t prio){assert(id==106 && prio==0xa0);started++;}
'''
test=r'''
int main(void){
 v3d_irq_start();assert(started==2);
 cs=INT_FLDONE|INT_OUTOMEM;hs=HUB_INT_TFUC;v3d_irq();
 assert(cs==(INT_OUTOMEM|INT_FRDONE) && !hs && !locked && notified==1 && gpu_irq_count==1 && gpu_irq_retired==1);
 error=-2;hs=HUB_INT_MMU_PTI;
 if(!setjmp(reset)){v3d_irq();assert(!"fault must abort before status acknowledgement");}
 assert(hs==HUB_INT_MMU_PTI && notified==1);locked=0;up=0;
 v3d_irq();v3d_irq_start();assert(started==2 && gpu_irq_count==2);
 puts("GPU IRQ PASS: core-0 routing, fault/overflow service before ACK, next-job status retained and wakeups outside GPU lock");
}
'''
with tempfile.TemporaryDirectory() as tmp:
 p=Path(tmp)/'irq.c';exe=Path(tmp)/'irq';p.write_text(prefix+body+test)
 subprocess.run(['cc','-std=c11','-O1','-g','-fno-pie','-no-pie','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
