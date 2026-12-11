/* GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include "gpu_submit_check.h"
static int owned(void *owner,uint32_t a,uint64_t n) {
    (void)owner;return a>=0x1000 && a<0x3000 && n<=0x3000-a;
}
static int handle(void *owner,uint32_t h) { (void)owner;return h==1 || h==2; }
int main(void) {
    uint32_t hs[2]={1,2};uint64_t base=(uintptr_t)hs;
    struct pin_v3d_submit_cl s={.bcl_start=0x1000,.bcl_end=0x1100,.rcl_start=0x1100,.rcl_end=0x1200,
        .qma=0x2000,.qms=4096,.qts=0x1800,.bo_handles=base,.bo_handle_count=2};
#define CHECK() gpu_submit_check(&s,0,owned,handle,base,sizeof(hs),16,0)
    assert(!CHECK());
    hs[1]=3;assert(CHECK()==PIN_E_BADF);hs[1]=2;
    s.rcl_end=0x4000;assert(CHECK()==PIN_E_ACCES);s.rcl_end=0x1200;
    s.bcl_start=0x4000;assert(CHECK()==PIN_E_INVAL);s.bcl_start=0x1000;
    s.qms=4097;assert(CHECK()==PIN_E_ACCES);s.qms=4096;
    s.qts=0x3000;assert(CHECK()==PIN_E_ACCES);s.qts=0x1800;
    s.bo_handle_count=UINT32_MAX;assert(CHECK()==PIN_E_INVAL);s.bo_handle_count=2;
    s.bo_handles=base+4;assert(CHECK()==PIN_E_INVAL);s.bo_handles=base;
    s.flags=4;assert(CHECK()==PIN_E_INVAL);s.flags=PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT;assert(!CHECK());s.flags=PIN_V3D_SUBMIT_CL_FLUSH_CACHE;assert(!CHECK());
    s.perfmon_id=1;assert(CHECK()==PIN_E_INVAL);s.perfmon_id=0;
    s.extensions=1;assert(CHECK()==PIN_E_INVAL);s.extensions=0;
    s.bo_handle_count=0;s.bo_handles=0;s.bcl_start=s.bcl_end=0;s.qma=s.qms=s.qts=0;
    assert(!CHECK()); // legacy render-only submission, owned RCL still required
    puts("GPU submit ownership PASS: ranges, handles, overflow, flags and legacy rendering");
}
