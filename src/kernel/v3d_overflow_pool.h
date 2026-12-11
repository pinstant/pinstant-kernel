/* GPL-2.0-or-later. Overflow pages remain owned through render completion. */
#ifndef V3D_OVERFLOW_POOL_H
#define V3D_OVERFLOW_POOL_H
#include <stdint.h>
#define V3D_OVERFLOW_CHUNKS 16
struct v3d_overflow_pool {uint64_t ticket[2];uint32_t pages[2];int bin;unsigned pending;};
static inline int v3d_overflow_begin(struct v3d_overflow_pool *p,uint64_t ticket) {
 if(!ticket || p->ticket[0]==ticket || p->ticket[1]==ticket)return -1;
 for(int i=0;i<2;i++)if(!p->ticket[i]) {p->ticket[i]=ticket;p->pages[i]=0;p->bin=i;return 0;}
 return -1;
}
static inline int v3d_overflow_take(struct v3d_overflow_pool *p) {
 if(p->bin<0 || p->bin>1 || !p->ticket[p->bin])return -2;
 uint32_t used=p->pages[0]|p->pages[1];
 for(unsigned i=0;i<V3D_OVERFLOW_CHUNKS;i++)if(!(used&(1u<<i))) {p->pages[p->bin]|=1u<<i;return (int)i;}
 return -1; // wait for an older renderer to release its pages
}
static inline int v3d_overflow_retire(struct v3d_overflow_pool *p,uint64_t ticket) {
 for(int i=0;i<2;i++)if(p->ticket[i]==ticket) {
  p->ticket[i]=0;p->pages[i]=0;if(p->bin==i)p->bin=-1;return 0;
 }
 return -1;
}
#endif
