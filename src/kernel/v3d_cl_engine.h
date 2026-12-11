// Polled V3D graphics/compute engine. Caller serializes access; abort must quiesce the GPU
// before it returns. No fence is completed merely because a job was admitted.
#ifndef V3D_CL_ENGINE_H
#define V3D_CL_ENGINE_H
#include "v3d.h"
enum v3d_cl_phase { V3D_CL_IDLE, V3D_CL_BIN, V3D_CL_RENDER, V3D_CL_COMPUTE,
                    V3D_CL_TMU_CLEAN, V3D_CL_L2_CLEAN };
struct v3d_cl_io {
    uint64_t (*now_us)(void);
    uint32_t (*counter)(int bin);
    void (*kick)(const struct v3d_submit_cl *,int bin);
    int (*service)(void);
    void (*abort)(int error);
    void (*compute)(const struct v3d_submit_csd *);
    void (*clean_start)(int l2);
    int (*clean_done)(int l2);
};
struct v3d_cl_engine {
    struct v3d_submit_cl job;
    struct v3d_submit_csd compute;
    const struct v3d_cl_io *io;
    enum v3d_cl_phase phase;
    uint32_t last;
    uint64_t deadline,timeout_us,issued,completed;
    int error;
};
static inline void v3d_cl_stage(struct v3d_cl_engine *e,int bin) {
    e->phase=bin?V3D_CL_BIN:V3D_CL_RENDER;
    e->last=e->io->counter(bin);
    uint64_t now=e->io->now_us();
    e->deadline=e->timeout_us>UINT64_MAX-now?UINT64_MAX:now+e->timeout_us;
    e->io->kick(&e->job,bin);
}
// -11 = busy; no state was changed. -10 = unavailable; -12 = ticket overflow.
static inline int v3d_cl_start(struct v3d_cl_engine *e,const struct v3d_submit_cl *s,
                               uint64_t timeout_us,uint64_t *ticket) {
    if(e->error)return e->error;
    if(e->phase!=V3D_CL_IDLE)return -11;
    if(e->issued==UINT64_MAX)return -12;
    if((s->flags&V3D_SUBMIT_CL_FLUSH_CACHE) && (!e->io->clean_start||!e->io->clean_done))return -10;
    e->job=*s;e->timeout_us=timeout_us;*ticket=++e->issued;
    v3d_cl_stage(e,s->bcl_start!=s->bcl_end);
    return 0;
}
static inline int v3d_csd_start(struct v3d_cl_engine *e,const struct v3d_submit_csd *s,
                                uint64_t timeout_us,uint64_t *ticket) {
    if(e->error)return e->error;
    if(e->phase!=V3D_CL_IDLE)return -11;
    if(e->issued==UINT64_MAX)return -12;
    if(!e->io->compute||!e->io->clean_start||!e->io->clean_done)return -10;
    e->compute=*s;e->timeout_us=timeout_us;*ticket=++e->issued;
    e->phase=V3D_CL_COMPUTE;e->last=e->io->counter(2);
    uint64_t now=e->io->now_us();
    e->deadline=timeout_us>UINT64_MAX-now?UINT64_MAX:now+timeout_us;
    e->io->compute(&e->compute);return 0;
}
static inline void v3d_cl_clean(struct v3d_cl_engine *e,int l2) {
    e->phase=l2?V3D_CL_L2_CLEAN:V3D_CL_TMU_CLEAN;
    uint64_t now=e->io->now_us();
    e->deadline=e->timeout_us>UINT64_MAX-now?UINT64_MAX:now+e->timeout_us;
    e->io->clean_start(l2);
}
static inline void v3d_cl_poll(struct v3d_cl_engine *e) {
    if(e->phase==V3D_CL_IDLE || e->error)return;
    int error=e->io->service();
    int cleaning=e->phase==V3D_CL_TMU_CLEAN||e->phase==V3D_CL_L2_CLEAN;
    int complete=!error && (cleaning?e->io->clean_done(e->phase==V3D_CL_L2_CLEAN):
        e->io->counter(e->phase==V3D_CL_COMPUTE?2:e->phase==V3D_CL_BIN)!=e->last);
    if(complete) {
        if(e->phase==V3D_CL_BIN) {v3d_cl_stage(e,0);return;}
        if(e->phase==V3D_CL_TMU_CLEAN) {v3d_cl_clean(e,1);return;}
        if(e->phase==V3D_CL_COMPUTE ||
           (e->phase==V3D_CL_RENDER && (e->job.flags&V3D_SUBMIT_CL_FLUSH_CACHE))) {
            v3d_cl_clean(e,0);return;
        }
        e->completed=e->issued;e->phase=V3D_CL_IDLE;return;
    }
    if(!error && e->io->now_us()>=e->deadline)error=-1;
    if(error) {
        e->error=error;
        e->io->abort(error); // MUST stop DMA before anyone can release BOs.
        e->phase=V3D_CL_IDLE;
    }
}
/* Retire immediately ready phase transitions in one poll. Stop at the first
 * pending hardware operation: this is bounded progress, never a busy wait.
 * A compute completion may already have both cache cleans ready by the time
 * the caller polls again; making each wait for another scheduler tick adds
 * avoidable latency to every dispatch. */
static inline void v3d_cl_poll_ready(struct v3d_cl_engine *e) {
    for(unsigned i=0;i<6;i++) {
        enum v3d_cl_phase before=e->phase;
        v3d_cl_poll(e);
        if(e->error || e->phase==V3D_CL_IDLE || e->phase==before)return;
    }
}
// 1 = incomplete; 0 = completed; negative = invalid/lost.
static inline int v3d_cl_status(const struct v3d_cl_engine *e,uint64_t ticket) {
    if(!ticket || ticket>e->issued)return -10;
    if(ticket<=e->completed)return 0;
    return e->error?e->error:1;
}
#endif
