/* GPL-2.0-or-later. Observed phase intervals, not hardware timestamp queries. */
#ifndef V3D_PHASE_STATS_H
#define V3D_PHASE_STATS_H
#include <stdint.h>
enum { V3D_OBS_IDLE, V3D_OBS_BIN, V3D_OBS_RENDER, V3D_OBS_COMPUTE,
       V3D_OBS_TMU_CLEAN, V3D_OBS_L2_CLEAN, V3D_OBS_COUNT };
struct v3d_phase_stats {
    uint64_t us[V3D_OBS_COUNT], since, cl_jobs, csd_jobs;
    unsigned phase, compute, initialized;
};
static inline uint64_t v3d_ticks_us(uint64_t ticks,uint64_t frequency) {
    return ticks/frequency*1000000ULL + ticks%frequency*1000000ULL/frequency;
}
static inline void v3d_phase_transition(struct v3d_phase_stats *s,unsigned phase,uint64_t now) {
    if(s->initialized)s->us[s->phase]+=now-s->since;
    s->phase=phase;s->since=now;s->initialized=1;
}
static inline void v3d_phase_complete(struct v3d_phase_stats *s,uint64_t now) {
    if(s->compute)s->csd_jobs++;else s->cl_jobs++;
    v3d_phase_transition(s,V3D_OBS_IDLE,now);
}
static inline void v3d_phase_snapshot(const struct v3d_phase_stats *s,uint64_t now,uint64_t out[V3D_OBS_COUNT]) {
    for(unsigned i=0;i<V3D_OBS_COUNT;i++)out[i]=s->us[i];
    if(s->initialized)out[s->phase]+=now-s->since;
}
#endif
