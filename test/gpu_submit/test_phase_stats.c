/* GPL-2.0-or-later. Real accounting helper with deterministic phase clocks. */
#include "v3d_phase_stats.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    struct v3d_phase_stats s={0};uint64_t v[V3D_OBS_COUNT];
    v3d_phase_transition(&s,V3D_OBS_IDLE,0);
    v3d_phase_transition(&s,V3D_OBS_BIN,10);
    v3d_phase_snapshot(&s,15,v);assert(v[0]==10 && v[1]==5 && s.us[1]==0);
    v3d_phase_snapshot(&s,20,v);assert(v[1]==10 && s.us[1]==0);
    v3d_phase_transition(&s,V3D_OBS_RENDER,30);
    v3d_phase_complete(&s,70);assert(s.cl_jobs==1 && !s.csd_jobs);
    s.compute=1;v3d_phase_transition(&s,V3D_OBS_COMPUTE,80);
    v3d_phase_transition(&s,V3D_OBS_TMU_CLEAN,100);
    v3d_phase_transition(&s,V3D_OBS_L2_CLEAN,105);
    v3d_phase_complete(&s,115);v3d_phase_snapshot(&s,120,v);
    assert(s.cl_jobs==1 && s.csd_jobs==1);
    assert(v[0]==25 && v[1]==20 && v[2]==40 && v[3]==20 && v[4]==5 && v[5]==10);
    uint64_t sum=0;for(unsigned i=0;i<V3D_OBS_COUNT;i++)sum+=v[i];assert(sum==120);
    assert(v3d_ticks_us(54000000,54000000)==1000000);
    assert(v3d_ticks_us(UINT64_C(54000000000000),54000000)==UINT64_C(1000000000000));
    assert(v3d_ticks_us(UINT64_MAX,54000000)==UINT64_C(341606371735362066));
    puts("GPU observed phase accounting PASS: monotonic snapshots, idle/bin/render/compute/clean attribution, job counts, long-uptime clock conversion");
}
