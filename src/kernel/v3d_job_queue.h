/* GPL-2.0-or-later. Bounded FIFO; legacy submissions execute strictly in order; explicitly independent binning
 * may run one job ahead of rendering.
 * Caller holds L_GPU. Entries contain copied descriptors, never user pointers.
 * Buffer frees must drain the entire queue before recycling GPU memory. */
#ifndef V3D_JOB_QUEUE_H
#define V3D_JOB_QUEUE_H
#include "v3d_cl_engine.h"
struct v3d_queued_job {
    union { struct v3d_submit_cl cl; struct v3d_submit_csd csd; } u;
    uint64_t timeout_us;
    unsigned compute;
};
struct v3d_job_queue {
    struct v3d_cl_engine engine;
    struct v3d_queued_job jobs[V3D_JOB_QUEUE_CAPACITY];
    uint64_t issued;
    unsigned head,count,peak;
    void (*begin)(void);
    void (*retired)(void);
    void (*begin_ticket)(uint64_t ticket);
    void (*retired_ticket)(uint64_t ticket);
    unsigned prefetch_enabled,prefetched;
    uint32_t prefetch_counter;
    uint64_t prefetch_deadline,prefetches;

};
static inline unsigned v3d_queue_active(const struct v3d_job_queue *q) {
 unsigned mask=q->engine.phase==V3D_CL_BIN?1:q->engine.phase==V3D_CL_RENDER?2:
   q->engine.phase==V3D_CL_COMPUTE?4:q->engine.phase>=V3D_CL_TMU_CLEAN?8:0;
 return mask|(q->prefetched==1?1:0);
}
static inline void v3d_queue_kick(struct v3d_job_queue *q) {
    if(!q->count || q->engine.error || q->engine.phase!=V3D_CL_IDLE)return;
    const struct v3d_queued_job *j=&q->jobs[q->head];
    uint64_t ticket;
    if(q->begin_ticket)q->begin_ticket(q->engine.issued+1);
    else if(q->begin)q->begin();
    int r=j->compute?v3d_csd_start(&q->engine,&j->u.csd,j->timeout_us,&ticket):
                     v3d_cl_start(&q->engine,&j->u.cl,j->timeout_us,&ticket);
    /* Capabilities and ticket space were checked before admission. */
    if(r) {q->engine.error=r;q->engine.io->abort(r);}
}
static inline void v3d_queue_prefetch(struct v3d_job_queue *q) {
    if(!q->prefetch_enabled || !q->begin_ticket || q->prefetched || q->count<2 ||
       q->engine.error || q->engine.phase!=V3D_CL_RENDER)return;
    const struct v3d_queued_job *j=&q->jobs[(q->head+1)%V3D_JOB_QUEUE_CAPACITY];
    if(j->compute || !(j->u.cl.flags&V3D_SUBMIT_CL_BIN_INDEPENDENT) ||
       j->u.cl.bcl_start==j->u.cl.bcl_end)return;
    q->prefetch_counter=q->engine.io->counter(1);
    uint64_t now=q->engine.io->now_us();
    q->prefetch_deadline=j->timeout_us>UINT64_MAX-now?UINT64_MAX:now+j->timeout_us;
    q->prefetched=1;++q->prefetches;
    q->begin_ticket(q->engine.issued+1);
    q->engine.io->kick(&j->u.cl,1);
}
static inline void v3d_queue_poll(struct v3d_job_queue *q) {
    uint64_t before=q->engine.completed;
    v3d_cl_poll_ready(&q->engine);
    if(q->engine.error)return;
    if(q->prefetched==1) {
        if(q->engine.io->counter(1)!=q->prefetch_counter)q->prefetched=2;
        else if(q->engine.io->now_us()>=q->prefetch_deadline) {
            q->engine.error=-1;q->engine.io->abort(-1);return;
        }
    }
    if(q->engine.completed!=before) {
        if(q->retired_ticket)q->retired_ticket(q->engine.completed);
        else if(q->retired)q->retired();
        q->head=(q->head+1)%V3D_JOB_QUEUE_CAPACITY;--q->count;
        if(q->prefetched) {
            const struct v3d_queued_job *j=&q->jobs[q->head];
            q->engine.job=j->u.cl;q->engine.timeout_us=j->timeout_us;
            ++q->engine.issued;
            unsigned state=q->prefetched;q->prefetched=0;
            if(state==2)v3d_cl_stage(&q->engine,0);
            else {
                // Adopt the already-running binner without kicking it twice.
                q->engine.phase=V3D_CL_BIN;q->engine.last=q->prefetch_counter;
                q->engine.deadline=q->prefetch_deadline;
            }
        }
    }
    v3d_queue_kick(q);v3d_queue_prefetch(q);
}
/* Poll before admission. A full queue changes neither counters nor descriptors. */
static inline int v3d_queue_admit(struct v3d_job_queue *q,const void *job,
                                  int compute,uint64_t timeout_us,uint64_t *ticket) {
    if(q->engine.error)return q->engine.error;
    if(q->count==V3D_JOB_QUEUE_CAPACITY)return -11;
    if(q->issued==UINT64_MAX)return -12;
    const struct v3d_cl_io *io=q->engine.io;
    if(compute ? (!io->compute || !io->clean_start || !io->clean_done) :
       (((const struct v3d_submit_cl *)job)->flags&V3D_SUBMIT_CL_FLUSH_CACHE) &&
        (!io->clean_start || !io->clean_done))return -10;
    struct v3d_queued_job *j=&q->jobs[(q->head+q->count)%V3D_JOB_QUEUE_CAPACITY];
    j->compute=!!compute;j->timeout_us=timeout_us;
    if(compute)j->u.csd=*(const struct v3d_submit_csd *)job;
    else j->u.cl=*(const struct v3d_submit_cl *)job;
    *ticket=++q->issued;++q->count;
    if(q->count>q->peak)q->peak=q->count;
    v3d_queue_kick(q);v3d_queue_prefetch(q);
    return q->engine.error?q->engine.error:0;
}
static inline int v3d_queue_status(const struct v3d_job_queue *q,uint64_t ticket) {
    if(!ticket || ticket>q->issued)return -10;
    if(ticket<=q->engine.completed)return 0;
    return q->engine.error?q->engine.error:1;
}
#endif
