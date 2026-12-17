#ifndef V3D_H
#define V3D_H

// v3d.c - bare-metal V3D 4.2 (BCM2711) bring-up, shaped as a "mini DRM v3d":
// buffer objects in one GPU address space behind the V3D MMU, get_param,
// submit_cl (bin + render), compute dispatch and wait. The names and structs mirror Linux's
// include/uapi/drm/v3d_drm.h so Mesa's v3d/v3dv can sit on top later.
//
// Gate: USE_V3D (default 1). Everything is polled with timeouts; any failure
// during bring-up leaves the GPU off. A wedged active DMA engine requires reset.

#include <stdint.h>

#ifndef USE_V3D
#define USE_V3D 1
#endif

// DRM_V3D_PARAM_* (same numbering as v3d_drm.h)
enum {
    V3D_PARAM_V3D_UIFCFG = 0,
    V3D_PARAM_V3D_HUB_IDENT1,
    V3D_PARAM_V3D_HUB_IDENT2,
    V3D_PARAM_V3D_HUB_IDENT3,
    V3D_PARAM_V3D_CORE0_IDENT0,
    V3D_PARAM_V3D_CORE0_IDENT1,
    V3D_PARAM_V3D_CORE0_IDENT2,
    V3D_PARAM_SUPPORTS_TFU,
    V3D_PARAM_SUPPORTS_CSD,
    V3D_PARAM_SUPPORTS_CACHE_FLUSH,
};

// A buffer object: CPU mapping (non-cacheable) + its V3D virtual address.
struct v3d_bo {
    void     *map;
    uint32_t  offset;        // GPU VA (drm_v3d_get_bo_offset)
    uint32_t  size;
};

// drm_v3d_submit_cl, minus syncobjs / BO lists (one address space).
struct v3d_submit_cl {
    uint32_t bcl_start, bcl_end;    // binner CL (empty range = render only)
    uint32_t rcl_start, rcl_end;    // render CL
    uint32_t qma, qms;              // tile allocation memory: address, size
    uint32_t qts;                   // tile state data array address
    uint32_t flags;
};
// V3D 4.2 compute dispatch registers. CFG0 is written last to start execution.
struct v3d_submit_csd { uint32_t cfg[7]; };
#define V3D_SUBMIT_CL_FLUSH_CACHE (1u << 0)
#define V3D_SUBMIT_CL_BIN_INDEPENDENT (1u << 1)
#define V3D_JOB_QUEUE_CAPACITY 32
/* BCM2711 device tree: GIC_SPI 74, hence GIC interrupt ID 32+74. */
#define V3D_IRQ_ID 106

int  v3d_init(void);                         // power, clocks, ident, MMU; 1 = up
int  v3d_up(void);
// Scanout may also be a CPU buffer outside the identity-mapped arenas.
int v3d_pool_contains(const void *buf, uint32_t size);
uint32_t v3d_pool_used(void);
void v3d_pool_stats(uint32_t bytes[2], uint32_t used[2], uint32_t arena_peak[2], uint32_t *peak);   /* per arena, and the total peak since boot */
uint32_t v3d_pool_size(void);
int  v3d_get_param(int param, uint64_t *value);
int  v3d_perf_json(char *out,int n); /* Read-only remote timing/clock diagnostics. */
/* Performance overlay: cumulative observed us (bin, render, compute, cache cleans), completed jobs, pool bytes. 0 = V3D down. */
int  v3d_perf_counters(uint64_t us[4],uint64_t *jobs,uint32_t *pool_used,uint32_t *pool_size);
uint32_t v3d_core_clock_hz(void);       /* firmware V3D clock, 0 = down */
int  v3d_bo_create(struct v3d_bo *bo, uint32_t size);   // 0 = ok
void v3d_bo_free(struct v3d_bo *bo);                    // GPU must be done with it
int  v3d_bo_create_at(struct v3d_bo *bo, uint32_t offset, uint32_t size);  // exact range (suspend restore), not zeroed
void v3d_invalidate_caches(void);                        // GPU caches (after the CPU rewrote BOs)
int  v3d_submit_cl(const struct v3d_submit_cl *s, uint32_t timeout_ms);  // 0 = done
// Bounded FIFO of copied descriptors; one hardware job executes at a time.
// Submit returns on admission; core 0 advances jobs/cache maintenance in order.
// Buffer frees drain the FIFO. Wait returns 1 on timeout, admission -11 if full.
int v3d_submit_cl_async(const struct v3d_submit_cl *,uint32_t timeout_ms,uint64_t *ticket);
int v3d_submit_csd_async(const struct v3d_submit_csd *,uint32_t timeout_ms,uint64_t *ticket);
/* Same admission; the owner-validated BO handle list feeds read-only diagnostics. */
int v3d_submit_cl_async_bos(const struct v3d_submit_cl *,uint32_t timeout_ms,uint64_t *ticket,const uint32_t *handles,uint32_t count);
int v3d_submit_csd_async_bos(const struct v3d_submit_csd *,uint32_t timeout_ms,uint64_t *ticket,const uint32_t *handles,uint32_t count);
int v3d_jobs_json(int part,char *out,int n); /* Read-only per-job/lane-gate diagnostics. */
void v3d_note_chain(uint32_t bos);           /* Diagnostic: a chained binner list was admitted. */
void v3d_note_drain(int kind,uint64_t us);   /* Diagnostic: time spent draining for wait_bo. */
uint64_t v3d_clock_us(void);
int v3d_wait_ticket(uint64_t ticket,uint64_t timeout_us);
void v3d_poll(void);
void v3d_irq_start(void); // core 0 after SMP hand-over
void v3d_irq(void);
void v3d_wait_idle(void);

// Spike S-B demo: GPU clears into a buffer shown as an HVS plane.
void v3d_demo_init(void);
void v3d_demo_frame(void);                   // call once per frame

#endif
