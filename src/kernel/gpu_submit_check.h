/* Per-owner submission checks. Apart from the chained binner walk below this
 * does not validate embedded CL packets, and nothing here provides hardware
 * address-space isolation: the owner can still rewrite a list after the check.
 * GPL-2.0-or-later. */
#ifndef GPU_SUBMIT_CHECK_H
#define GPU_SUBMIT_CHECK_H
#include <stdint.h>
#include "pin_abi.h"
typedef int (*gpu_owned_range_fn)(void *,uint32_t,uint64_t);
typedef int (*gpu_owned_handle_fn)(void *,uint32_t);
/* Owned bytes starting at a GPU address: pointer plus the count left in that
 * BO, or NULL when the address is not inside a live BO of this owner. */
typedef const uint8_t *(*gpu_owned_span_fn)(void *,uint32_t,uint32_t *);
#define GPU_BCL_MAX_JUMPS 1024u          /* BRANCH and sub-list calls in one binner list */
#define GPU_BCL_MAX_BYTES (64u<<20)      /* packets walked; also ends any cycle */
/* V3D 4.2 control-list packet lengths, generated from Mesa's
 * src/broadcom/cle/v3d_packet.xml (gen_pack_header.py, version 42).
 * 0 = not a packet a supplied binner list may contain. HALT and the
 * auto-chained branch are deliberately absent. */
static const uint8_t gpu_v42_packet_bytes[128]={
    [1]=1,[4]=1,[5]=1,[6]=1,[7]=1,[8]=1,[9]=1,[10]=1,[11]=1,[12]=1,[13]=1,[14]=2,
    [16]=5,[17]=5,[18]=1,[19]=1,[20]=9,[21]=2,[22]=8,[23]=3,[25]=2,[26]=1,[27]=1,[29]=13,
    [30]=13,[31]=1,[32]=10,[33]=11,[34]=14,[36]=10,[37]=11,[38]=14,[39]=14,[43]=9,[44]=9,
    [54]=5,[55]=5,[56]=2,[57]=5,[64]=5,[65]=5,[66]=5,[67]=5,[71]=2,[72]=5,[73]=9,[74]=2,
    [75]=1,[76]=3,[77]=10,[80]=6,[83]=2,[84]=5,[86]=9,[87]=5,[88]=1,[89]=5,[91]=5,[92]=5,
    [96]=4,[97]=1,[98]=5,[99]=1,[100]=5,[104]=5,[105]=5,[106]=9,[107]=9,[108]=9,[109]=9,
    [110]=9,[111]=9,[119]=2,[120]=9,[121]=9,[122]=9,[123]=5,[124]=4,[125]=1,[126]=2};
/* A binner list that does not fit one BO is continued with BRANCH packets, as
 * Mesa emits them. Follow the list exactly as the hardware will from start
 * until it reaches end: every packet must lie wholly inside one owned BO,
 * every BRANCH / BRANCH_TO_SUB_LIST target must be owned, sub-lists nest one
 * level and must return, and the walk is bounded so cycles are refused.
 * Returns 0 and the number of jumps followed. */
static inline int gpu_bcl_chain_check(void *owner,gpu_owned_span_fn span,
                                      uint32_t start,uint32_t end,uint32_t *jumps_out)
{
    uint32_t at=start,left=0,jumps=0,resume=0;
    uint64_t walked=0;
    const uint8_t *p=0;
    int sub=0;
    if(!span)return PIN_E_ACCES;
    for(;;) {
        if(!sub && at==end){if(jumps_out)*jumps_out=jumps;return 0;}
        if(!p || !left){p=span(owner,at,&left);if(!p || !left)return PIN_E_ACCES;}
        unsigned op=p[0],n=op<128?gpu_v42_packet_bytes[op]:0;
        if(!n)return PIN_E_INVAL;
        if(op==74){                              // transform feedback specs carry inline 16-bit entries
            if(left<2)return PIN_E_ACCES;
            n=2+2*(p[1]&31u);
        }
        if(n>left)return PIN_E_ACCES;
        if(!sub && end>at && end-at<n)return PIN_E_INVAL;   // end inside a packet
        walked+=n;
        if(walked>GPU_BCL_MAX_BYTES)return PIN_E_INVAL;
        if(op==16 || op==17) {
            uint32_t target=(uint32_t)p[1]|(uint32_t)p[2]<<8|(uint32_t)p[3]<<16|(uint32_t)p[4]<<24;
            if(++jumps>GPU_BCL_MAX_JUMPS)return PIN_E_INVAL;
            if(op==17){if(sub)return PIN_E_INVAL;sub=1;resume=at+n;}
            at=target;p=0;continue;
        }
        if(op==18){if(!sub)return PIN_E_INVAL;sub=0;at=resume;p=0;continue;}
        at+=n;p+=n;left-=n;
    }
}
static inline int gpu_csd_check(const struct pin_v3d_submit_csd *s,
                                void *owner,gpu_owned_range_fn range,
                                gpu_owned_handle_fn handle,
                                uint64_t app_base,uint64_t app_size,
                                uint32_t max_handles)
{
    if(!s || s->in_sync || s->out_sync || s->perfmon_id || s->extensions ||
       s->flags || s->_pad0 || s->pad || (s->cfg[3]&0xfc000000u) ||
       (s->cfg[6]&3))return PIN_E_INVAL;
    for(unsigned i=0;i<4;i++)if(s->coef[i])return PIN_E_INVAL; // unused on V3D 4.2
    uint64_t groups=1;
    for(unsigned i=0;i<3;i++) {
        uint32_t n=s->cfg[i]>>16,base=s->cfg[i]&65535;
        if(!n || base+n>65535)return PIN_E_INVAL;
        groups*=n;
    }
    if(groups>UINT32_MAX)return PIN_E_INVAL;
    unsigned size=s->cfg[3]&255,wgs=(s->cfg[3]>>8)&15;
    if(!size)size=256;
    if(!wgs)wgs=16;
    unsigned batches=((s->cfg[3]>>12)&255)+1;
    if(batches!=(size*wgs+15)/16)return PIN_E_INVAL;
    uint64_t total=groups/wgs*batches+((groups%wgs)*size+15)/16;
    if(!total || total>UINT32_MAX || s->cfg[4]!=total-1)return PIN_E_INVAL;
    if(!range(owner,s->cfg[5]&~7u,8) || !range(owner,s->cfg[6],4))return PIN_E_ACCES;
    uint64_t length=(uint64_t)s->bo_handle_count*4;
    if(!s->bo_handle_count || s->bo_handle_count>max_handles || (s->bo_handles&3) ||
       s->bo_handles<app_base || s->bo_handles-app_base>=app_size ||
       length>app_size-(s->bo_handles-app_base))return PIN_E_INVAL;
    const uint32_t *handles=(const void *)(uintptr_t)s->bo_handles;
    for(uint32_t i=0;i<s->bo_handle_count;i++)if(!handle(owner,handles[i]))return PIN_E_BADF;
    return 0;
}
static inline int gpu_submit_check(const struct pin_v3d_submit_cl *s,
                                  void *owner,gpu_owned_range_fn range,
                                  gpu_owned_handle_fn handle,
                                  uint64_t app_base,uint64_t app_size,
                                  uint32_t max_handles,gpu_owned_span_fn span)
{
    if (!s || s->in_sync_bcl || s->in_sync_rcl || s->extensions ||
        s->perfmon_id || s->pad || (s->flags & ~(PIN_V3D_SUBMIT_CL_FLUSH_CACHE|PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT))) return PIN_E_INVAL;
    if (s->rcl_end <= s->rcl_start) return PIN_E_INVAL;
    if (!range(owner,s->rcl_start,(uint64_t)s->rcl_end-s->rcl_start)) return PIN_E_ACCES;
    // One BO holds the whole binner list, or it is a validated BRANCH chain
    // whose end may lie in a different (even lower-addressed) BO.
    if (s->bcl_end != s->bcl_start &&
        (s->bcl_end < s->bcl_start ||
         !range(owner,s->bcl_start,(uint64_t)s->bcl_end-s->bcl_start))) {
        if (!span) return s->bcl_end < s->bcl_start ? PIN_E_INVAL : PIN_E_ACCES;
        int chain=gpu_bcl_chain_check(owner,span,s->bcl_start,s->bcl_end,0);
        if (chain) return chain;
    }
    if ((s->qma || s->qms) && (!s->qma || !s->qms || !range(owner,s->qma,s->qms))) return PIN_E_ACCES;
    if (s->qts && !range(owner,s->qts,4)) return PIN_E_ACCES;
    if (s->bo_handle_count) {
        uint64_t length=(uint64_t)s->bo_handle_count*sizeof(uint32_t);
        if (s->bo_handle_count>max_handles || (s->bo_handles & 3) ||
            s->bo_handles<app_base || s->bo_handles-app_base>=app_size ||
            length>app_size-(s->bo_handles-app_base)) return PIN_E_INVAL;
        const uint32_t *handles=(const void *)(uintptr_t)s->bo_handles;
        for (uint32_t i=0;i<s->bo_handle_count;i++)
            if (!handle(owner,handles[i])) return PIN_E_BADF;
    }
    return 0;
}
#endif
