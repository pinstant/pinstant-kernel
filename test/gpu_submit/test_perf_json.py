"""Actual GPU diagnostic formatter: locking, read-only snapshots and bounds."""
from pathlib import Path
import json,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
source=(root/'src/kernel/v3d.c').read_text()
body=source[source.index('int v3d_perf_json('):source.index('\nvoid v3d_poll(',source.index('int v3d_perf_json('))]
prefix=r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "v3d_regs.h"
#include "v3d.h"
#include "v3d_phase_stats.h"
#include "v3d_activity_stats.h"
#define L_GPU ((void*)1)
#define FW_CLK_V3D 5
static int up=1,locked,masked;
static struct v3d_phase_stats phase_stats;
static struct v3d_activity_stats activity_stats={.since=50,.bin_render_us=2,.mask=3,.initialized=1};
static struct {uint64_t issued;struct {uint64_t completed;} engine;unsigned count,peak;uint64_t prefetches;} gpu_queue={2,{1},1,4,7};
static uint64_t gpu_irq_count=5,gpu_irq_retired=2;
int v3d_up(void){return up;}
static uint64_t gpu_now_us(void){return 100;}
static uint64_t spin_irq_save(void){assert(!masked);masked=1;return 0;}
static void spin_irq_restore(uint64_t f){(void)f;assert(masked);masked=0;}
static uint32_t mbox_get_clock(unsigned id){assert(masked && !locked && id==5);return 500000000;}
static uint64_t spin_lock_irqsave(void *p){assert(p==L_GPU && !locked && !masked);locked=masked=1;return 0;}
static void spin_unlock_irqrestore(void *p,uint64_t f){(void)f;assert(p==L_GPU && locked && masked);locked=masked=0;}
static uint32_t hub_rd(uint32_t r){assert(locked);return r==V3D_HUB_AXICFG?15:0;}
static uint32_t core_rd(uint32_t r){assert(locked && r==V3D_ERR_STAT);return ERR_VCDI;}
'''
test=r'''
int main(void){
 v3d_phase_transition(&phase_stats,V3D_OBS_IDLE,0);
 v3d_phase_transition(&phase_stats,V3D_OBS_COMPUTE,20);
 struct v3d_phase_stats before=phase_stats;
 char b[1024];int n=v3d_perf_json(b,sizeof b);assert(n>0 && n<(int)sizeof b-1);puts(b);
 assert(!memcmp(&before,&phase_stats,sizeof before) && !locked && !masked);
 for(int cap=0;cap<600;cap++){
  memset(b,0xa5,sizeof b);int k=v3d_perf_json(b+4,cap);
  assert(k>=0 && (cap?k<cap:k==0));
  for(int j=0;j<4;j++)assert((unsigned char)b[j]==0xa5);
  for(unsigned j=4+cap;j<sizeof b;j++)assert((unsigned char)b[j]==0xa5);
  if(cap)assert(b[4+k]==0);
 }
 up=0;assert(v3d_perf_json(b,sizeof b)>0 && !strcmp(b,"{\"up\":false}"));
 assert(!memcmp(&before,&phase_stats,sizeof before));
}
'''
with tempfile.TemporaryDirectory() as tmp:
 c=Path(tmp)/'test.c';exe=Path(tmp)/'test';c.write_text(prefix+body+test)
 subprocess.run(['cc','-std=c11','-O1','-g','-fno-pie','-no-pie','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-I'+str(root/'src/kernel'),str(c),'-o',str(exe)],check=True)
 result=json.loads(subprocess.check_output([str(exe)],text=True));assert result['clock_hz']==500000000 and result['axi_max_len']==15 and result['observed_us']['idle']==20 and result['observed_us']['compute']==80
 assert result['err_stat']==4096 and result['vcd_idle']==1
 assert result['queue_depth']==1 and result['queue_peak']==4 and result['queue_capacity']==32
 assert result['irq_count']==5 and result['irq_retired']==2
 assert result['bin_prefetches']==7 and result['active_lanes']==3 and result['bin_render_overlap_us']==52
 print('GPU diagnostic JSON PASS: clock outside GPU lock, read-only snapshot, all buffer sizes, raw idle status, valid JSON and unavailable device')
