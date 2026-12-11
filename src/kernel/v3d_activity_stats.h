/* GPL-2.0-or-later. Software-observed lane overlap, separate from exclusive phases. */
#ifndef V3D_ACTIVITY_STATS_H
#define V3D_ACTIVITY_STATS_H
#include <stdint.h>
struct v3d_activity_stats {uint64_t since,bin_render_us;unsigned mask,initialized;};
static inline void v3d_activity_transition(struct v3d_activity_stats *s,unsigned mask,uint64_t now) {
 if(s->initialized && (s->mask&3)==3)s->bin_render_us+=now-s->since;
 s->mask=mask;s->since=now;s->initialized=1;
}
static inline uint64_t v3d_activity_snapshot(const struct v3d_activity_stats *s,uint64_t now) {
 return s->bin_render_us+(s->initialized && (s->mask&3)==3?now-s->since:0);
}
#endif
