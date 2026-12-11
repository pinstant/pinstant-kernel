/* GPL-2.0-or-later. Read-only per-job and lane-gate diagnostics for the serial V3D FIFO.
 *
 * Nothing here schedules work. It answers three questions about a workload:
 *   1. Where does hardware time go, per kind of job (class table + recent trace)?
 *   2. How long does one hardware lane sit idle while the FIFO holds a job for it
 *      behind a job of the other lane (the cost of the serial CSD/CL gate)?
 *   3. Would that waiting job have been independent of everything ahead of it by
 *      Linux's implicit rule (no shared buffer object), or does it share BOs?
 * Times are software-observed intervals between polls/IRQs, like v3d_phase_stats;
 * they include completion-observation latency and are not GPU timestamps.
 * Sharing a BO does not prove a data dependency (read-only sharing is common) and
 * a disjoint BO set does not prove independence from Vulkan barriers; both are
 * reported as counts, never used to reorder anything. Caller holds L_GPU. */
#ifndef V3D_JOB_STATS_H
#define V3D_JOB_STATS_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "v3d_cl_engine.h"
#define V3D_JS_HANDLES 16384u
#define V3D_JS_WORDS (V3D_JS_HANDLES/64u)
#define V3D_JS_CLASSES 40
#define V3D_JS_TRACE 128
#define V3D_JS_KEY 5
/* Gate classes for a job waiting behind the other lane. */
enum { V3D_JS_DISJOINT, V3D_JS_COMMON_ONLY, V3D_JS_SPECIFIC, V3D_JS_GATES };
struct v3d_js_rec {
    uint64_t ticket,admit_us,start_us;
    uint32_t key[V3D_JS_KEY],work,prebin_us,bin_us,exec_us,clean_us,gate_us[V3D_JS_GATES];
    uint32_t conflict,specific;          /* ring-position masks of live jobs sharing a BO */
    uint16_t nbos,shared_min;
    uint8_t compute,started;
    uint64_t bos[V3D_JS_WORDS];
};
struct v3d_js_class {
    uint32_t id,key[V3D_JS_KEY];
    uint8_t compute,used;
    uint64_t last,n,work,queued_us,prebin_us,bin_us,exec_us,clean_us,gate_us[V3D_JS_GATES],gate_n[V3D_JS_GATES];
    uint32_t exec_min,exec_max,bos_max;
};
struct v3d_js_trace {
    uint64_t ticket,start_us;
    uint32_t cls,queued_us,prebin_us,bin_us,exec_us,clean_us,gate_us[V3D_JS_GATES],work;
    uint16_t nbos,shared_min;
    uint8_t compute;
};
/* Snapshot-able part: copied under the lock, formatted outside it. */
struct v3d_js_pub {
    uint64_t now,admitted[2],retired[2];
    uint64_t gate_us[2][V3D_JS_GATES];    /* [waiter is compute][class] */
    uint64_t gate_jobs[2][V3D_JS_GATES+1];/* per retired job: worst class seen, last = never gated */
    uint64_t shared_hist[5];              /* SPECIFIC waiters: fewest BOs shared with one job ahead: 1,2,3-4,5-8,9+ */
    uint64_t idle_empty_us,idle_queued_us,busy_us;
    uint64_t drain_calls[3],drain_us[3];  /* [0] BO-free idle drains, [1] wait_bo drains, [2] main-thread fence waits */
    uint64_t chained_jobs;                /* CL jobs whose binner list BRANCHed across BOs */
    uint32_t chained_bos_max;             /* most BOs one such list passed through */
    uint32_t pool_bytes[2],pool_used[2],pool_arena_peak[2],pool_peak; /* BO pool per arena, filled in when read; peak live bytes since boot */
    uint32_t common_bos,next_class,trace_head,trace_count;
    struct v3d_js_class cls[V3D_JS_CLASSES];
    struct v3d_js_trace trace[V3D_JS_TRACE];
};
struct v3d_job_stats {
    struct v3d_js_pub pub;
    struct v3d_js_rec rec[V3D_JOB_QUEUE_CAPACITY];
    uint64_t common[V3D_JS_WORDS];
    uint64_t since,running,completed,waiter;
    unsigned phase,live,prefetch,gate,initialized,common_valid;
};
static inline struct v3d_js_rec *v3d_js_rec(struct v3d_job_stats *s,uint64_t ticket) {
    struct v3d_js_rec *r=&s->rec[ticket%V3D_JOB_QUEUE_CAPACITY];
    return ticket && r->ticket==ticket?r:0;
}
static inline uint32_t v3d_js_sat(uint32_t a,uint64_t b) { return b>UINT32_MAX-a?UINT32_MAX:a+(uint32_t)b; }
/* Record a successfully admitted job. completed = tickets already retired. */
static inline void v3d_js_admit(struct v3d_job_stats *s,uint64_t ticket,int compute,
                                const uint32_t key[V3D_JS_KEY],uint32_t work,
                                const uint32_t *handles,uint32_t count,uint64_t now,uint64_t completed) {
    struct v3d_js_rec *r=&s->rec[ticket%V3D_JOB_QUEUE_CAPACITY];
    memset(r,0,sizeof *r);
    r->ticket=ticket;r->admit_us=now;r->compute=!!compute;r->work=work;
    memcpy(r->key,key,sizeof r->key);
    for(uint32_t i=0;handles && i<count;i++) {
        uint32_t h=(handles[i]-1u)%V3D_JS_HANDLES;
        if(!(r->bos[h/64]&(1ull<<(h%64)))) {r->bos[h/64]|=1ull<<(h%64);if(r->nbos<UINT16_MAX)r->nbos++;}
    }
    ++s->pub.admitted[r->compute];
    if(!r->nbos)return; /* internal kernel jobs carry no handle list */
    if(!s->common_valid) {memcpy(s->common,r->bos,sizeof s->common);s->common_valid=1;}
    else for(unsigned w=0;w<V3D_JS_WORDS;w++)s->common[w]&=r->bos[w];
    uint32_t common=0;
    for(unsigned w=0;w<V3D_JS_WORDS;w++)common+=(uint32_t)__builtin_popcountll(s->common[w]);
    s->pub.common_bos=common;
    for(uint64_t t=completed+1;t<ticket;t++) {
        const struct v3d_js_rec *o=v3d_js_rec(s,t);
        if(!o)continue;
        unsigned shared=0,specific=0;
        for(unsigned w=0;w<V3D_JS_WORDS;w++) {
            uint64_t x=r->bos[w]&o->bos[w];
            if(!x)continue;
            shared+=(unsigned)__builtin_popcountll(x);
            if(x&~s->common[w])specific=1;
        }
        if(!shared)continue;
        r->conflict|=1u<<(t%V3D_JOB_QUEUE_CAPACITY);
        if(specific) {
            r->specific|=1u<<(t%V3D_JOB_QUEUE_CAPACITY);
            if(!r->shared_min || shared<r->shared_min)r->shared_min=(uint16_t)(shared>UINT16_MAX?UINT16_MAX:shared);
        }
    }
}
static inline void v3d_js_retire(struct v3d_job_stats *s,struct v3d_js_rec *r) {
    struct v3d_js_pub *p=&s->pub;
    struct v3d_js_class *c=0,*oldest=&p->cls[0];
    for(unsigned i=0;i<V3D_JS_CLASSES;i++) {
        struct v3d_js_class *k=&p->cls[i];
        if(k->used && k->compute==r->compute && !memcmp(k->key,r->key,sizeof k->key)) {c=k;break;}
        if(!k->used) {if(oldest->used)oldest=k;}
        else if(oldest->used && k->last<oldest->last)oldest=k;
    }
    if(!c) { /* new class, replacing the least recently retired one when full */
        c=oldest;memset(c,0,sizeof *c);
        c->used=1;c->id=++p->next_class;c->compute=r->compute;memcpy(c->key,r->key,sizeof c->key);
        c->exec_min=UINT32_MAX;
    }
    uint32_t queued=(uint32_t)(r->started && r->start_us>=r->admit_us?
        (r->start_us-r->admit_us>UINT32_MAX?UINT32_MAX:r->start_us-r->admit_us):0);
    c->last=r->ticket;c->n++;c->work+=r->work;c->queued_us+=queued;c->prebin_us+=r->prebin_us;
    c->bin_us+=r->bin_us;c->exec_us+=r->exec_us;c->clean_us+=r->clean_us;
    if(r->exec_us<c->exec_min)c->exec_min=r->exec_us;
    if(r->exec_us>c->exec_max)c->exec_max=r->exec_us;
    if(r->nbos>c->bos_max)c->bos_max=r->nbos;
    int worst=-1;
    for(int g=0;g<V3D_JS_GATES;g++)if(r->gate_us[g]) {c->gate_us[g]+=r->gate_us[g];c->gate_n[g]++;worst=g;}
    ++p->gate_jobs[r->compute][worst<0?V3D_JS_GATES:worst];
    if(worst==V3D_JS_SPECIFIC) {
        unsigned m=r->shared_min;
        ++p->shared_hist[m<=1?0:m==2?1:m<=4?2:m<=8?3:4];
    }
    ++p->retired[r->compute];
    struct v3d_js_trace *t=&p->trace[p->trace_head];
    p->trace_head=(p->trace_head+1)%V3D_JS_TRACE;
    if(p->trace_count<V3D_JS_TRACE)p->trace_count++;
    t->ticket=r->ticket;t->start_us=r->start_us;t->cls=c->id;t->queued_us=queued;
    t->prebin_us=r->prebin_us;t->bin_us=r->bin_us;t->exec_us=r->exec_us;t->clean_us=r->clean_us;
    memcpy(t->gate_us,r->gate_us,sizeof t->gate_us);t->work=r->work;
    t->nbos=r->nbos;t->shared_min=r->shared_min;t->compute=r->compute;
    r->ticket=0;
}
/* Call after every queue poll/admission with the engine's current state.
 * running = ticket in the engine (valid when phase is not idle), issued = last
 * admitted ticket, prefetched = 1 while the next job's binner overlaps RENDER. */
static inline void v3d_js_observe(struct v3d_job_stats *s,uint64_t now,unsigned phase,
                                  uint64_t running,uint64_t completed,uint64_t issued,unsigned prefetched) {
    struct v3d_js_pub *p=&s->pub;
    /* Waiters poll in tight loops under the GPU lock: an unchanged state must cost
     * a few compares. The open interval keeps accumulating from s->since. */
    if(s->initialized && s->phase==phase && s->running==running && s->completed==completed &&
       s->live==(unsigned)(issued-completed) && s->prefetch==(prefetched==1))return;
    if(s->initialized) {
        uint64_t dt=now-s->since;
        struct v3d_js_rec *r;
        if(s->phase==V3D_CL_IDLE && !s->prefetch) {
            if(s->live)p->idle_queued_us+=dt;else p->idle_empty_us+=dt;
            if(dt>=500000)s->common_valid=0; /* a new workload phase: relearn shared BOs */
        } else {
            p->busy_us+=dt;
            if(s->phase!=V3D_CL_IDLE && (r=v3d_js_rec(s,s->running))) {
                if(s->phase==V3D_CL_BIN)r->bin_us=v3d_js_sat(r->bin_us,dt);
                else if(s->phase==V3D_CL_RENDER||s->phase==V3D_CL_COMPUTE)r->exec_us=v3d_js_sat(r->exec_us,dt);
                else r->clean_us=v3d_js_sat(r->clean_us,dt);
            }
        }
        if(s->prefetch && (r=v3d_js_rec(s,s->running+1)))r->prebin_us=v3d_js_sat(r->prebin_us,dt);
        if(s->waiter && (r=v3d_js_rec(s,s->waiter))) {
            r->gate_us[s->gate]=v3d_js_sat(r->gate_us[s->gate],dt);
            p->gate_us[r->compute][s->gate]+=dt;
        }
    }
    for(uint64_t t=s->completed+1;t<=completed;t++) {
        struct v3d_js_rec *r=v3d_js_rec(s,t);
        if(r)v3d_js_retire(s,r);
    }
    s->completed=completed;s->phase=phase;s->running=running;
    s->live=(unsigned)(issued-completed);s->prefetch=prefetched==1;s->waiter=0;
    struct v3d_js_rec *head=phase!=V3D_CL_IDLE?v3d_js_rec(s,running):0;
    if(head) {
        if(!head->started) {head->started=1;head->start_us=now;}
        uint32_t ahead=0;
        for(uint64_t t=running;t<=issued;t++) {
            const struct v3d_js_rec *o=v3d_js_rec(s,t);
            if(!o)break;
            if(o->compute!=head->compute) { /* first job for the idle lane */
                s->waiter=t;
                s->gate=(o->specific&ahead)?V3D_JS_SPECIFIC:(o->conflict&ahead)?V3D_JS_COMMON_ONLY:V3D_JS_DISJOINT;
                break;
            }
            ahead|=1u<<(t%V3D_JOB_QUEUE_CAPACITY);
        }
    }
    s->since=now;s->initialized=1;
}
static inline void v3d_js_drain(struct v3d_job_stats *s,int kind,uint64_t us) {
    ++s->pub.drain_calls[kind];s->pub.drain_us[kind]+=us;
}
/* Bounded JSON append: returns the new length, or n (full) once truncated. */
#define V3D_JS_PUT(...) do { if(k<n) { int a_=snprintf(out+k,(size_t)(n-k),__VA_ARGS__); \
    k=a_<0||a_>=n-k?n:k+a_; } } while(0)
/* part 0: totals and the class table. Returns bytes written, or -1 if it did not fit. */
static inline int v3d_js_json_summary(const struct v3d_js_pub *p,char *out,int n) {
    int k=0;
    if(n<=0)return -1;
    V3D_JS_PUT("{\"ok\":true,\"now_us\":%llu,\"admitted\":[%llu,%llu],\"retired\":[%llu,%llu],"
        "\"busy_us\":%llu,\"idle_empty_us\":%llu,\"idle_queued_us\":%llu,\"common_bos\":%u,"
        "\"drain\":{\"bo_free_calls\":%llu,\"bo_free_us\":%llu,\"wait_bo_calls\":%llu,\"wait_bo_us\":%llu,"
        "\"main_wait_calls\":%llu,\"main_wait_us\":%llu},\"chained_bcl\":{\"jobs\":%llu,\"max_bos\":%u},"
        "\"pool\":{\"bytes\":[%u,%u],\"used\":[%u,%u],\"arena_peak\":[%u,%u],\"peak\":%u},",
        (unsigned long long)p->now,(unsigned long long)p->admitted[0],(unsigned long long)p->admitted[1],
        (unsigned long long)p->retired[0],(unsigned long long)p->retired[1],
        (unsigned long long)p->busy_us,(unsigned long long)p->idle_empty_us,(unsigned long long)p->idle_queued_us,
        p->common_bos,(unsigned long long)p->drain_calls[0],(unsigned long long)p->drain_us[0],
        (unsigned long long)p->drain_calls[1],(unsigned long long)p->drain_us[1],
        (unsigned long long)p->drain_calls[2],(unsigned long long)p->drain_us[2],
        (unsigned long long)p->chained_jobs,p->chained_bos_max,
        p->pool_bytes[0],p->pool_bytes[1],p->pool_used[0],p->pool_used[1],p->pool_arena_peak[0],p->pool_arena_peak[1],p->pool_peak);
    static const char *const lane[2]={"cl_behind_csd","csd_behind_cl"};
    for(int w=0;w<2;w++)
        V3D_JS_PUT("\"%s\":{\"disjoint_us\":%llu,\"common_only_us\":%llu,\"specific_us\":%llu,"
            "\"jobs\":{\"disjoint\":%llu,\"common_only\":%llu,\"specific\":%llu,\"never_gated\":%llu}},",
            lane[w],(unsigned long long)p->gate_us[w][0],(unsigned long long)p->gate_us[w][1],
            (unsigned long long)p->gate_us[w][2],(unsigned long long)p->gate_jobs[w][0],
            (unsigned long long)p->gate_jobs[w][1],(unsigned long long)p->gate_jobs[w][2],
            (unsigned long long)p->gate_jobs[w][3]);
    V3D_JS_PUT("\"specific_shared_hist\":[%llu,%llu,%llu,%llu,%llu],\"classes\":[",
        (unsigned long long)p->shared_hist[0],(unsigned long long)p->shared_hist[1],
        (unsigned long long)p->shared_hist[2],(unsigned long long)p->shared_hist[3],
        (unsigned long long)p->shared_hist[4]);
    int first=1;
    for(unsigned i=0;i<V3D_JS_CLASSES;i++) {
        const struct v3d_js_class *c=&p->cls[i];
        if(!c->used)continue;
        V3D_JS_PUT("%s[%u,%u,[%u,%u,%u,%u,%u],%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,[%llu,%llu,%llu],[%llu,%llu,%llu]]",
            first?"":",",c->id,(unsigned)c->compute,c->key[0],c->key[1],c->key[2],c->key[3],c->key[4],
            (unsigned long long)c->n,(unsigned long long)c->work,(unsigned long long)c->queued_us,
            (unsigned long long)c->prebin_us,(unsigned long long)c->bin_us,(unsigned long long)c->exec_us,
            (unsigned long long)c->clean_us,c->exec_min==UINT32_MAX?0:c->exec_min,c->exec_max,c->bos_max,
            (unsigned long long)c->gate_us[0],(unsigned long long)c->gate_us[1],(unsigned long long)c->gate_us[2],
            (unsigned long long)c->gate_n[0],(unsigned long long)c->gate_n[1],(unsigned long long)c->gate_n[2]);
        first=0;
    }
    V3D_JS_PUT("]}\n");
    return k<n?k:-1;
}
/* part 1: the most recently retired jobs, oldest first. */
static inline int v3d_js_json_trace(const struct v3d_js_pub *p,char *out,int n) {
    int k=0;
    if(n<=0)return -1;
    V3D_JS_PUT("{\"ok\":true,\"now_us\":%llu,\"trace\":[",(unsigned long long)p->now);
    for(unsigned i=0;i<p->trace_count;i++) {
        const struct v3d_js_trace *t=&p->trace[(p->trace_head+V3D_JS_TRACE-p->trace_count+i)%V3D_JS_TRACE];
        V3D_JS_PUT("%s[%llu,%u,%u,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u]",i?",":"",
            (unsigned long long)t->ticket,t->cls,(unsigned)t->compute,(unsigned long long)t->start_us,
            t->queued_us,t->prebin_us,t->bin_us,t->exec_us,t->clean_us,
            t->gate_us[0],t->gate_us[1],t->gate_us[2],t->work,(unsigned)t->nbos,(unsigned)t->shared_min);
    }
    V3D_JS_PUT("]}\n");
    return k<n?k:-1;
}
#undef V3D_JS_PUT
#endif
