// v3d.c - bare-metal V3D 4.2 bring-up for the BCM2711 (spike S-B, GPU_PLAN.md).
//
// A "mini DRM v3d": the kernel half that Mesa's v3d/v3dv expect underneath
// them, done without Linux:
//   - power + clock via the firmware mailbox (as Linux raspberrypi-power /
//     clk-raspberrypi), then the BCM2711 PM/ASB steps mainline Linux does
//     for the V3D domain (drivers/pmdomain/bcm/bcm2835-power.c),
//   - ident registers -> get_param,
//   - the V3D MMU: one 4 MB page table for a 4 GB GPU address space over a
//     non-cacheable pool of two arenas (.gpumem and the fixed range in
//     v3d_pool.h, both mapped Normal-NC by mmu.c); GPU VA == ARM physical
//     address for pool memory, everything else invalid,
//   - buffer objects (v3d_pool.h: first fit, then a bump pointer, per arena),
//   - submit_cl: binner CL then render CL, completion by polling the CLE
//     flush/frame counters (interrupt status polled for MMU faults and
//     binner out-of-memory). Every wait has a timeout.
//
// Register usage, MMU setup, cache maintenance and job kick-off follow Linux
// drivers/gpu/drm/v3d (v3d_drv.c, v3d_gem.c, v3d_mmu.c, v3d_sched.c,
// v3d_irq.c; GPL-2.0+, Copyright (C) 2014-2018 Broadcom) and Mesa's
// src/broadcom/simulator/v3dx_simulator.c (MIT, Copyright (C) 2014-2017
// Broadcom), which drives the same registers with polling. The demo's
// control lists mirror Mesa's gallium v3d glClear path (v3dx_draw.c
// v3dX(start_binning), v3dx_job.c bcl_epilogue, v3dx_rcl.c v3dX(emit_rcl);
// MIT, Copyright (C) 2017 Broadcom).

#include "v3d.h"
#include "v3d_regs.h"
#include "v3d_cl.h"
#include "io.h"
#include "kernel.h"
#include "mb.h"
#include "dbg.h"
#include "hvs.h"
#include "fb.h"
#include "sine.h"
#include "spin.h"
#include "smp.h"
#include "v3d_cl_engine.h"
#include "v3d_tri_shaders.h"
#include "v3d_phase_stats.h"
#include "v3d_job_queue.h"
#include "v3d_overflow_pool.h"
#include "v3d_pool.h"
#include "v3d_activity_stats.h"
#include "v3d_job_stats.h"
#include "gic.h"
#include <stdio.h>

#if USE_V3D

#define V3D_HUB_BASE   (PERIPHERAL_BASE + 0xC00000UL)   // bus 0x7ec00000
#define V3D_CORE_BASE  (PERIPHERAL_BASE + 0xC04000UL)   // bus 0x7ec04000
#define RPIVID_ASB     (PERIPHERAL_BASE + 0xC11000UL)   // bus 0x7ec11000 (DT pm "rpivid_asb")
#define PM_GRAFX       (PERIPHERAL_BASE + 0x10010CUL)   // DT pm @7e100000 + 0x10c
#define PM_PASSWORD    0x5a000000u
#define PM_V3DRSTN     BIT(6)
#define ASB_V3D_S_CTRL 0x08
#define ASB_V3D_M_CTRL 0x0c
#define ASB_AXI_BRDG_ID 0x20
#define ASB_REQ_STOP   BIT(0)
#define ASB_ACK        BIT(1)

// Firmware property tags / ids (Linux soc/bcm2835/raspberrypi-firmware.h,
// dt-bindings/power/raspberrypi-power.h). Firmware domain = DT index + 1.
#define FW_GET_CLOCK_STATE   0x00030001
#define FW_SET_CLOCK_STATE   0x00038001
#define FW_GET_DOMAIN_STATE  0x00030030
#define FW_SET_DOMAIN_STATE  0x00038030
#define FW_CLK_V3D           5
#define FW_DOMAIN_V3D        (10 + 1)

static inline uint32_t hub_rd(uint32_t r)  { return *(volatile uint32_t *)(V3D_HUB_BASE + r); }
static inline void hub_wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(V3D_HUB_BASE + r) = v; }
static inline uint32_t core_rd(uint32_t r) { return *(volatile uint32_t *)(V3D_CORE_BASE + r); }
static inline void core_wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(V3D_CORE_BASE + r) = v; }

// --- GPU memory: page table + BO pool, non-cacheable (mmu.c) ---
#define PT_ENTRIES   (1u << 20)                 // 4 GB / 4 KB pages
#ifndef V3D_POOL_MB
#define V3D_POOL_MB  198                        // arena 0, in the kernel image: link.ld keeps _end below the system drive write queue at 288 MB
#endif
#define POOL_BYTES   ((uint32_t)V3D_POOL_MB << 20)
static uint32_t __attribute__((aligned(4096), section(".gpumem"))) pt[PT_ENTRIES];
static uint8_t  __attribute__((aligned(4096), section(".gpumem"))) pool[POOL_BYTES];
// Freed-range tables cover each whole arena, including a temporary restore
// split, so a program using the larger handle table cannot silently lose
// freed ranges.
static uint32_t free0_off[V3D_ARENA_MAX_FREE(POOL_BYTES)], free0_len[V3D_ARENA_MAX_FREE(POOL_BYTES)];
static uint32_t free1_off[V3D_ARENA_MAX_FREE(V3D_POOL2_BYTES)], free1_len[V3D_ARENA_MAX_FREE(V3D_POOL2_BYTES)];
static struct v3d_arena arenas[V3D_POOL_ARENAS] = {
    { pool, POOL_BYTES, 0, 0, 0, V3D_ARENA_MAX_FREE(POOL_BYTES), free0_off, free0_len },
    { (uint8_t *)(uintptr_t)V3D_POOL2_BASE, V3D_POOL2_BYTES, 0, 0, 0, V3D_ARENA_MAX_FREE(V3D_POOL2_BYTES), free1_off, free1_len },
};
int v3d_pool_contains(const void *buf, uint32_t size)
{
    for (int i=0; i<V3D_POOL_ARENAS; ++i) {
        uintptr_t off = (uintptr_t)buf - (uintptr_t)arenas[i].base;
        if (off < arenas[i].bytes && size <= arenas[i].bytes - off) return 1;
    }
    return 0;
}
static uint32_t pool_peak;                      // most live bytes since boot (diagnostic)
uint32_t v3d_pool_used(void) { return v3d_pool_total(arenas, V3D_POOL_ARENAS, 1); }
uint32_t v3d_pool_size(void) { return v3d_pool_total(arenas, V3D_POOL_ARENAS, 0); }
void v3d_pool_stats(uint32_t bytes[V3D_POOL_ARENAS], uint32_t used[V3D_POOL_ARENAS], uint32_t arena_peak[V3D_POOL_ARENAS], uint32_t *peak)
{
    for (int i = 0; i < V3D_POOL_ARENAS; i++) { bytes[i] = arenas[i].bytes; used[i] = arenas[i].used; arena_peak[i] = arenas[i].peak; }
    *peak = pool_peak;
}

// Log helpers: debug overlay + the latest V3D line pinned (slot 5), so a
// single screenshot shows how far bring-up got even after the log scrolls.
static void vlog(const char *s)
{
    dbg_log(s);
    dbg_pin(5, s);
}
static void vlog_num(const char *a, uint64_t v, int hex)
{
    char b[96];
    int n = 0;
    while (*a && n < 60) b[n++] = *a++;
    char t[24];
    int k = 0;
    if (hex) {
        b[n++] = '0'; b[n++] = 'x';
        do { int d = (int)(v & 15); t[k++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v >>= 4; } while (v);
    } else {
        int neg = (int64_t)v < 0;
        if (neg) { b[n++] = '-'; v = (uint64_t)-(int64_t)v; }
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    }
    while (k) b[n++] = t[--k];
    b[n] = 0;
    vlog(b);
}
static void vloghex(const char *a, uint64_t v) { vlog_num(a, v, 1); }
static void vlogdec(const char *a, long v)     { vlog_num(a, (uint64_t)v, 0); }

static int up, dead;
static uint32_t ident[7];                       // UIFCFG, HUB 1-3, CORE0 0-2
static uint32_t scratch_va;                     // MMU "illegal address" page
static struct v3d_bo ovf;                       // binner overflow memory
#define OVF_CHUNK (512u * 1024)
#define OVF_BYTES (8u << 20)
static uint32_t jobs_ok, jobs_bad;

static void zero(void *p, uint32_t n)           // n multiple of 8
{
    volatile uint64_t *q = p;
    for (uint32_t i = 0; i < n / 8; i++) q[i] = 0;
}

// One firmware property call with up to 3 request words; returns the first
// response value word in *out (if non-null). 0 = ok.
static int fw_prop(uint32_t tag, uint32_t a, uint32_t b, uint32_t c, int nwords, uint32_t *out)
{
    mbox[0] = 9 * 4; mbox[1] = MBOX_REQUEST;
    mbox[2] = tag; mbox[3] = (uint32_t)nwords * 4; mbox[4] = 0;
    mbox[5] = a; mbox[6] = b; mbox[7] = c;
    mbox[8] = MBOX_TAG_LAST;
    if (!mbox_call(MBOX_CH_PROP) || !(mbox[4] & 0x80000000u)) return -1;
    if (out) { out[0] = mbox[5]; out[1] = mbox[6]; }
    return 0;
}

// --- power (firmware domain + clock, then mainline's PM/ASB steps) ---
static int asb_enable(uint32_t reg)
{
    uint32_t v = mmio_read(RPIVID_ASB + reg);
    if (!(v & ASB_REQ_STOP) && !(v & ASB_ACK)) return 0;       // already running
    mmio_write(RPIVID_ASB + reg, PM_PASSWORD | (v & ~ASB_REQ_STOP));
    uint64_t d = deadline_ms(5);
    while (mmio_read(RPIVID_ASB + reg) & ASB_ACK)
        if (expired(d)) return -1;
    return 0;
}

static int power_on(void)
{
    uint32_t r[2];
    if (fw_prop(FW_GET_DOMAIN_STATE, FW_DOMAIN_V3D, 0, 0, 2, r) == 0)
        vlogdec("v3d: fw domain state before ", (long)r[1]);
    if (fw_prop(FW_SET_DOMAIN_STATE, FW_DOMAIN_V3D, 1, 0, 2, r) != 0) {
        vlog("v3d: SET_DOMAIN_STATE failed");
        return -1;
    }
    vlogdec("v3d: fw domain state now ", (long)r[1]);
    uint32_t dom_now = r[1];

    if (fw_prop(FW_SET_CLOCK_STATE, FW_CLK_V3D, 1, 0, 2, r) == 0)
        vloghex("v3d: clock state ", r[1]);
    unsigned int max = mbox_get_max_clock(FW_CLK_V3D);
    mbox_set_clock(FW_CLK_V3D, max);
    unsigned int mhz = mbox_get_clock(FW_CLK_V3D) / 1000000;
    vlogdec("v3d: clock MHz ", (long)mhz);
    {
        static char fw[48];
        int n = 0;
        const char *p = "fw: V3D domain ";
        while (*p) fw[n++] = *p++;
        fw[n++] = (char)('0' + (dom_now & 1));
        p = "  clock MHz "; while (*p) fw[n++] = *p++;
        char t[8]; int k = 0; unsigned x = mhz;
        do { t[k++] = (char)('0' + x % 10); x /= 10; } while (x);
        while (k) fw[n++] = t[--k];
        fw[n] = 0;
        dbg_pin(3, fw);
    }

    uint32_t grafx = mmio_read(PM_GRAFX);
    uint32_t brdg = mmio_read(RPIVID_ASB + ASB_AXI_BRDG_ID);
    uint32_t m = mmio_read(RPIVID_ASB + ASB_V3D_M_CTRL), s = mmio_read(RPIVID_ASB + ASB_V3D_S_CTRL);
    vloghex("v3d: PM_GRAFX ", grafx);
    vloghex("v3d: ASB id ", brdg);
    vloghex("v3d: ASB M/S ", ((uint64_t)m << 32) | s);
    {
        static char pw[72];
        const char *h = "0123456789abcdef";
        int n = 0;
        const char *p = "pwr: GRAFX ";
        while (*p) pw[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) pw[n++] = h[(grafx >> i) & 15];
        p = " ASB M "; while (*p) pw[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) pw[n++] = h[(m >> i) & 15];
        p = " S "; while (*p) pw[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) pw[n++] = h[(s >> i) & 15];
        pw[n] = 0;
        dbg_pin(2, pw);
    }
    if (brdg != 0x62726467u) { vloghex("v3d: bad ASB bridge id ", brdg); return -1; }   // "brdg" (BCM2835_BRDG_ID)
    if (!(grafx & PM_V3DRSTN)) {
        vlog("v3d: deassert PM V3D reset");
        mmio_write(PM_GRAFX, PM_PASSWORD | grafx | PM_V3DRSTN);
    }
    if (asb_enable(ASB_V3D_M_CTRL) || asb_enable(ASB_V3D_S_CTRL)) {
        vlog("v3d: ASB enable timed out");
        return -1;
    }
    uint32_t m2 = mmio_read(RPIVID_ASB + ASB_V3D_M_CTRL), s2 = mmio_read(RPIVID_ASB + ASB_V3D_S_CTRL);
    vloghex("v3d: ASB M/S now ", ((uint64_t)m2 << 32) | s2);
    {
        static char pw2[80];
        const char *h = "0123456789abcdef";
        int n = 0;
        const char *p = "pwr: PM_GRAFX ";
        while (*p) pw2[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) pw2[n++] = h[(grafx >> i) & 15];
        p = "  ASB M/S "; while (*p) pw2[n++] = *p++;
        pw2[n++] = h[m & 15]; pw2[n++] = '/'; pw2[n++] = h[s & 15];
        p = " -> "; while (*p) pw2[n++] = *p++;
        pw2[n++] = h[m2 & 15]; pw2[n++] = '/'; pw2[n++] = h[s2 & 15];
        p = " (bit0 REQ_STOP, bit1 ACK)"; while (*p) pw2[n++] = *p++;
        pw2[n] = 0;
        dbg_pin(2, pw2);
    }
    return 0;
}

// --- MMU (v3d_mmu.c) ---
static int mmu_flush(void)
{
    hub_wr(V3D_MMUC_CONTROL, MMUC_CONTROL_FLUSH | MMUC_CONTROL_ENABLE);
    uint64_t d = deadline_ms(100);
    while (hub_rd(V3D_MMUC_CONTROL) & MMUC_CONTROL_FLUSHING)
        if (expired(d)) return -1;
    hub_wr(V3D_MMU_CTL, hub_rd(V3D_MMU_CTL) | MMU_CTL_TLB_CLEAR);
    d = deadline_ms(100);
    while (hub_rd(V3D_MMU_CTL) & MMU_CTL_TLB_CLEARING)
        if (expired(d)) return -2;
    return 0;
}

static void map_pages(uint32_t va, uint64_t pa, uint32_t size)
{
    for (uint32_t off = 0; off < size; off += 4096)
        pt[(va + off) >> 12] = (uint32_t)((pa + off) >> 12) | V3D_PTE_WRITEABLE | V3D_PTE_VALID;
}

static int mmu_init(void)
{
    zero(pt, sizeof(pt));
    // GPU VA == ARM physical for the pool (the V3D sits on the SCB, where
    // bus == physical: no dma-ranges offset, unlike the 0xC0000000 VC alias).
    for (int i = 0; i < V3D_POOL_ARENAS; i++)
        map_pages((uint32_t)(uintptr_t)arenas[i].base, (uintptr_t)arenas[i].base, arenas[i].bytes);
    __asm__ volatile("dsb sy" ::: "memory");

    struct v3d_bo scratch;
    if (v3d_bo_create(&scratch, 4096)) return -1;
    scratch_va = scratch.offset;

    hub_wr(V3D_MMU_PT_PA_BASE, (uint32_t)((uintptr_t)pt >> 12));
    hub_wr(V3D_MMU_CTL, MMU_CTL_ENABLE | MMU_CTL_PT_INVALID_ENABLE |
                        MMU_CTL_PT_INVALID_ABORT | MMU_CTL_PT_INVALID_INT |
                        MMU_CTL_WRITE_VIOLATION_ABORT | MMU_CTL_WRITE_VIOLATION_INT |
                        MMU_CTL_CAP_EXCEEDED_ABORT | MMU_CTL_CAP_EXCEEDED_INT);
    hub_wr(V3D_MMU_ILLEGAL_ADDR, (scratch_va >> 12) | MMU_ILLEGAL_ADDR_ENABLE);
    hub_wr(V3D_MMUC_CONTROL, MMUC_CONTROL_ENABLE);
    return mmu_flush();
}

// --- caches (v3d_gem.c v3d_invalidate_caches, V3D 4.2 subset) ---
static void invalidate_caches(void)
{
    core_wr(V3D_CTL_L2TCACTL, L2TCACTL_L2TFLS | L2TCACTL_FLM_FLUSH);
    core_wr(V3D_CTL_SLCACTL, 0x0f0f0f0fu);       // TVCCS, TDCCS, UCC, ICC
}
void v3d_invalidate_caches(void) { v3d_wait_idle(); if (v3d_up()) invalidate_caches(); }

int v3d_bo_create(struct v3d_bo *bo, uint32_t size)
{
    uint8_t *map;
    if (v3d_pool_alloc(arenas, V3D_POOL_ARENAS, size, &map, &size)) return -1;
    bo->map = map;
    bo->offset = (uint32_t)(uintptr_t)map;
    bo->size = size;
    uint32_t used = v3d_pool_used();
    if (used > pool_peak) pool_peak = used;
    zero(bo->map, size);
    return 0;
}

// Claim exactly [offset, offset + size) of the pool (offset = the GPU VA a
// BO had before), for programs restored from a suspend snapshot whose
// memory still holds the old addresses. -1 if any of it is in use.
int v3d_bo_create_at(struct v3d_bo *bo, uint32_t offset, uint32_t size)
{
    if (v3d_pool_alloc_at(arenas, V3D_POOL_ARENAS, offset, size, &size)) return -1;
    bo->map = (void *)(uintptr_t)offset;
    bo->offset = offset;
    bo->size = size;
    uint32_t used = v3d_pool_used();
    if (used > pool_peak) pool_peak = used;
    return 0;
}

// Return a BO to the pool. The caller guarantees no queued or running GPU
// job still references it (pgl defers frees until its frame has completed).
void v3d_bo_free(struct v3d_bo *bo)
{
    v3d_wait_idle(); // no GPU may retain this allocation when it re-enters the pool

    if (!bo->map || !bo->size) return;
    v3d_pool_free(arenas, V3D_POOL_ARENAS, (uintptr_t)bo->map, bo->size);
    bo->map = 0; bo->size = 0; bo->offset = 0;
}

int v3d_up(void) { return up && !__atomic_load_n(&dead,__ATOMIC_ACQUIRE); }

int v3d_get_param(int param, uint64_t *value)
{
    if (!up) return -1;
    switch (param) {
    case V3D_PARAM_V3D_UIFCFG: case V3D_PARAM_V3D_HUB_IDENT1: case V3D_PARAM_V3D_HUB_IDENT2:
    case V3D_PARAM_V3D_HUB_IDENT3: case V3D_PARAM_V3D_CORE0_IDENT0:
    case V3D_PARAM_V3D_CORE0_IDENT1: case V3D_PARAM_V3D_CORE0_IDENT2:
        *value = ident[param]; return 0;
    case V3D_PARAM_SUPPORTS_TFU:   *value = !!(ident[1] & HUB_IDENT1_WITH_TFU); return 0;
    case V3D_PARAM_SUPPORTS_CSD:   *value = 1; return 0;
    case V3D_PARAM_SUPPORTS_CACHE_FLUSH: *value = 1; return 0;
    }
    return -1;
}

static void dump_state(const char *why)
{
    vlog(why);
    vloghex("  CT0 CA/EA ", ((uint64_t)core_rd(V3D_CLE_CT0CA) << 32) | core_rd(V3D_CLE_CT0EA));
    vloghex("  CT1 CA/EA ", ((uint64_t)core_rd(V3D_CLE_CT1CA) << 32) | core_rd(V3D_CLE_CT1EA));
    vloghex("  CT0CS/CT1CS ", ((uint64_t)core_rd(V3D_CLE_CT0CS) << 32) | core_rd(V3D_CLE_CT1CS));
    vloghex("  BFC/RFC ", ((uint64_t)core_rd(V3D_CLE_BFC) << 32) | core_rd(V3D_CLE_RFC));
    vloghex("  INT core/hub ", ((uint64_t)core_rd(V3D_CTL_INT_STS) << 32) | hub_rd(V3D_HUB_INT_STS));
    vloghex("  MMU CTL/VIO ", ((uint64_t)hub_rd(V3D_MMU_CTL) << 32) | hub_rd(V3D_MMU_VIO_ADDR));
    vloghex("  ERR_STAT/FDBGS ", ((uint64_t)core_rd(V3D_ERR_STAT) << 32) | core_rd(V3D_ERR_FDBGS));
}

// Only this state machine touches CL execution registers after initialization.
// Core 0 progresses it between chores; foreground polling is also supported.
static struct v3d_overflow_pool overflow_pool={.bin=-1};
static struct v3d_job_queue gpu_queue;
static struct v3d_phase_stats phase_stats;
static uint64_t gpu_now_us(void) { return v3d_ticks_us(read_cntpct(),read_cntfrq()); }
static uint32_t gpu_counter(int kind) {
    return kind==2?CSD_STATUS_COMPLETED(core_rd(V3D_CSD_STATUS)):
        core_rd(kind?V3D_CLE_BFC:V3D_CLE_RFC)&255;
}
static void gpu_kick(const struct v3d_submit_cl *s,int bin) {
    phase_stats.compute=0;
    v3d_phase_transition(&phase_stats,bin?V3D_OBS_BIN:V3D_OBS_RENDER,gpu_now_us());
    __asm__ volatile("dsb sy" ::: "memory");
    invalidate_caches();
    if(bin) {
        core_wr(V3D_PTB_BPOS,0);
        if(s->qma) {core_wr(V3D_CLE_CT0QMA,s->qma);core_wr(V3D_CLE_CT0QMS,s->qms);}
        if(s->qts)core_wr(V3D_CLE_CT0QTS,CLE_CT0QTS_ENABLE|s->qts);
        core_wr(V3D_CLE_CT0QBA,s->bcl_start);core_wr(V3D_CLE_CT0QEA,s->bcl_end);
    } else {
        core_wr(V3D_CLE_CT1QBA,s->rcl_start);core_wr(V3D_CLE_CT1QEA,s->rcl_end);
    }
}
static int gpu_service(void) {
    if(hub_rd(V3D_HUB_INT_STS)&(HUB_INT_MMU_WRV|HUB_INT_MMU_PTI|HUB_INT_MMU_CAP))return -2;
    if(core_rd(V3D_CTL_INT_STS)&INT_GMPV)return -2;
    if(core_rd(V3D_CTL_INT_STS)&INT_OUTOMEM) {
        core_wr(V3D_CTL_INT_CLR,INT_OUTOMEM);
        overflow_pool.pending=1;
    }
    if(overflow_pool.pending) {
        int page=v3d_overflow_take(&overflow_pool);
        if(page==-2)return -3;
        if(page>=0) {
            core_wr(V3D_PTB_BPOA,ovf.offset+(uint32_t)page*OVF_CHUNK);
            core_wr(V3D_PTB_BPOS,OVF_CHUNK);overflow_pool.pending=0;
        }
        // No free page: the binner stays stalled while the old renderer can
        // finish. Its IRQ/poll releases pages; the next poll resumes this bin.
    }
    return 0;
}
static void gpu_compute(const struct v3d_submit_csd *s) {
    phase_stats.compute=1;
    v3d_phase_transition(&phase_stats,V3D_OBS_COMPUTE,gpu_now_us());
    __asm__ volatile("dsb sy" ::: "memory");
    invalidate_caches();
    // See Linux v6.12 drivers/gpu/drm/v3d/v3d_sched.c: CFG0 is the kick.
    for(unsigned i=1;i<7;i++)core_wr(V3D_CSD_QUEUED_CFG0+4*i,s->cfg[i]);
    core_wr(V3D_CSD_QUEUED_CFG0,s->cfg[0]);
}
static void gpu_clean_start(int l2) {
    v3d_phase_transition(&phase_stats,l2?V3D_OBS_L2_CLEAN:V3D_OBS_TMU_CLEAN,gpu_now_us());
    // TMU write combiner first, then write back dirty L2T cache lines.
    // Completion fences must not signal until both operations have finished.
    if(l2){core_wr(V3D_CTL_L2TFLSTA,0);core_wr(V3D_CTL_L2TFLEND,~0u);}
    core_wr(V3D_CTL_L2TCACTL,l2?L2TCACTL_L2TFLS|L2TCACTL_FLM_CLEAN:L2TCACTL_TMUWCF);
}
static int gpu_clean_done(int l2) {
    return !(core_rd(V3D_CTL_L2TCACTL)&(l2?L2TCACTL_L2TFLS:L2TCACTL_TMUWCF));
}
static void gpu_abort(int error) {
    __atomic_store_n(&dead,1,__ATOMIC_RELEASE);
    vlogdec("v3d: asynchronous job failed ",error);
    dump_state("v3d: rebooting before releasing GPU-visible memory");
    // There is no validated in-place GPU reset yet. A SoC reset is the only
    // recovery which guarantees a wedged DMA engine cannot write into freed BOs.
    pi_watchdog_emergency(); // no filesystem/foreground callbacks while GPU locks are held
    for(;;)__asm__ volatile("wfe");
}
static const struct v3d_cl_io gpu_io={.now_us=gpu_now_us,.counter=gpu_counter,.kick=gpu_kick,
    .service=gpu_service,.abort=gpu_abort,.compute=gpu_compute,
    .clean_start=gpu_clean_start,.clean_done=gpu_clean_done};
static void gpu_job_begin_ticket(uint64_t ticket) {
    // Do not clear shared IRQ status here: another renderer may still run.
    if(v3d_overflow_begin(&overflow_pool,ticket))gpu_abort(-3);
}
static void gpu_job_retired_ticket(uint64_t ticket) {
    if(v3d_overflow_retire(&overflow_pool,ticket))gpu_abort(-3);
    v3d_phase_complete(&phase_stats,gpu_now_us());
    __asm__ volatile("dsb sy" ::: "memory");
}
static struct v3d_job_queue gpu_queue={.engine={.io=&gpu_io},.prefetch_enabled=1,
    .begin_ticket=gpu_job_begin_ticket,.retired_ticket=gpu_job_retired_ticket};
static uint64_t gpu_irq_count,gpu_irq_retired;
static struct v3d_activity_stats activity_stats;
static struct v3d_job_stats job_stats;
static void gpu_observe(void) {
    unsigned mask=v3d_queue_active(&gpu_queue);
    uint64_t now=gpu_now_us();v3d_activity_transition(&activity_stats,mask,now);
    v3d_js_observe(&job_stats,now,(unsigned)gpu_queue.engine.phase,gpu_queue.engine.issued,
                   gpu_queue.engine.completed,gpu_queue.issued,gpu_queue.prefetched);
    unsigned phase=(unsigned)gpu_queue.engine.phase;
    if(phase==V3D_CL_IDLE && (mask&1))phase=V3D_OBS_BIN;
    if(phase_stats.phase!=phase)v3d_phase_transition(&phase_stats,phase,now);
}

void appthreads_gpu_notify(void) __attribute__((weak));
static void gpu_notify(int retired) { if(retired && appthreads_gpu_notify)appthreads_gpu_notify(); }
static int gpu_poll_locked(void) {
    uint64_t before=gpu_queue.engine.completed;
    v3d_queue_poll(&gpu_queue);gpu_observe();
    return before!=gpu_queue.engine.completed;
}

/* Diagnostic job key. CL: the first twelve render-list bytes (frame size and
 * target configuration), render-list length and flags. CSD: shader address and
 * dispatch shape; the batch count is accumulated as work instead. */
static void gpu_note_cl(uint64_t ticket,const struct v3d_submit_cl *s,const uint32_t *handles,uint32_t count) {
    uint32_t key[V3D_JS_KEY]={0,0,0,s->rcl_end-s->rcl_start,
        (s->flags&0xffu)|(s->bcl_start!=s->bcl_end?0x100u:0)};
    uintptr_t address=s->rcl_start;
    if(s->rcl_end-s->rcl_start>=12u && v3d_pool_find(arenas,V3D_POOL_ARENAS,address,12))
        memcpy(key,(const void *)address,12);
    v3d_js_admit(&job_stats,ticket,0,key,s->bcl_end-s->bcl_start,handles,count,
                 gpu_now_us(),gpu_queue.engine.completed);
}
static void gpu_note_csd(uint64_t ticket,const struct v3d_submit_csd *s,const uint32_t *handles,uint32_t count) {
    uint32_t key[V3D_JS_KEY]={s->cfg[5]&~7u,s->cfg[3],s->cfg[0]>>16,s->cfg[1]>>16,s->cfg[2]>>16};
    v3d_js_admit(&job_stats,ticket,1,key,s->cfg[4]+1u,handles,count,
                 gpu_now_us(),gpu_queue.engine.completed);
}
/* Read-only job diagnostics. Part 0 snapshots under the GPU lock and formats
 * totals plus the class table outside it; part 1 formats that snapshot's trace. */
int v3d_jobs_json(int part,char *out,int n) {
    static struct v3d_js_pub snapshot;
    if(n<=0)return -1;
    if(!v3d_up()) { int k=snprintf(out,n,"{\"ok\":false,\"up\":false}\n");return k<n?k:-1; }
    if(part==0) {
        uint64_t irq=spin_lock_irqsave(L_GPU);
        snapshot=job_stats.pub;snapshot.now=gpu_now_us();
        v3d_pool_stats(snapshot.pool_bytes,snapshot.pool_used,snapshot.pool_arena_peak,&snapshot.pool_peak);
        spin_unlock_irqrestore(L_GPU,irq);
        return v3d_js_json_summary(&snapshot,out,n);
    }
    return v3d_js_json_trace(&snapshot,out,n);
}
void v3d_note_drain(int kind,uint64_t us) {
    uint64_t irq=spin_lock_irqsave(L_GPU);
    v3d_js_drain(&job_stats,kind<0||kind>2?0:kind,us);
    spin_unlock_irqrestore(L_GPU,irq);
}
void v3d_note_chain(uint32_t bos) {
    uint64_t irq=spin_lock_irqsave(L_GPU);
    ++job_stats.pub.chained_jobs;
    if(bos>job_stats.pub.chained_bos_max)job_stats.pub.chained_bos_max=bos;
    spin_unlock_irqrestore(L_GPU,irq);
}
uint64_t v3d_clock_us(void) { return gpu_now_us(); }

/* Remote diagnostics only: no extra GPU kick/poll and no mailbox wait while
 * holding the GPU lock. Samples include completion-observation latency. */
int v3d_perf_json(char *out,int n) {
    if(n<=0)return 0;
    if(!v3d_up()) { int k=snprintf(out,n,"{\"up\":false}");return k<n?k:n-1; }
    uint64_t irq=spin_irq_save();
    uint32_t clock=mbox_get_clock(FW_CLK_V3D);
    spin_irq_restore(irq);
    uint64_t values[V3D_OBS_COUNT],now,issued,completed,cl,csd,irqs,irq_retired;
    uint64_t overlap,prefetches;
    uint32_t axi,errors,mmu;unsigned phase,queued,peak,active;
    irq=spin_lock_irqsave(L_GPU);
    now=gpu_now_us();v3d_phase_snapshot(&phase_stats,now,values);
    phase=phase_stats.phase;cl=phase_stats.cl_jobs;csd=phase_stats.csd_jobs;
    issued=gpu_queue.issued;completed=gpu_queue.engine.completed;
    queued=gpu_queue.count;peak=gpu_queue.peak;
    irqs=gpu_irq_count;irq_retired=gpu_irq_retired;
    overlap=v3d_activity_snapshot(&activity_stats,now);active=activity_stats.mask;prefetches=gpu_queue.prefetches;
    axi=hub_rd(V3D_HUB_AXICFG);errors=core_rd(V3D_ERR_STAT);
    mmu=hub_rd(V3D_MMU_CTL)&(MMU_CTL_CAP_EXCEEDED|MMU_CTL_PT_INVALID|MMU_CTL_WRITE_VIOLATION);
    spin_unlock_irqrestore(L_GPU,irq);
    static const char *names[]={"idle","bin","render","compute","tmu_clean","l2_clean"};
    int k=snprintf(out,n,"{\"up\":true,\"sample_us\":%llu,\"clock_hz\":%u,\"axi_cfg\":%u,\"axi_max_len\":%u,\"err_stat\":%u,\"vcd_idle\":%u,\"mmu_faults\":%u,\"phase\":\"%s\",\"issued\":%llu,\"completed\":%llu,\"queue_depth\":%u,\"queue_peak\":%u,\"queue_capacity\":%u,\"irq_count\":%llu,\"irq_retired\":%llu,\"bin_prefetches\":%llu,\"active_lanes\":%u,\"bin_render_overlap_us\":%llu,\"cl_jobs\":%llu,\"csd_jobs\":%llu,\"observed_us\":{\"idle\":%llu,\"bin\":%llu,\"render\":%llu,\"compute\":%llu,\"tmu_clean\":%llu,\"l2_clean\":%llu}}",
        (unsigned long long)now,clock,axi,axi&15u,errors,!!(errors&ERR_VCDI),mmu,names[phase],
        (unsigned long long)issued,(unsigned long long)completed,queued,peak,V3D_JOB_QUEUE_CAPACITY,
        (unsigned long long)irqs,(unsigned long long)irq_retired,
        (unsigned long long)prefetches,active,(unsigned long long)overlap,
        (unsigned long long)cl,(unsigned long long)csd,
        (unsigned long long)values[0],(unsigned long long)values[1],(unsigned long long)values[2],
        (unsigned long long)values[3],(unsigned long long)values[4],(unsigned long long)values[5]);
    return k<n?k:n-1;
}

void v3d_poll(void) {
    if(!up)return;
    uint64_t irq=spin_lock_irqsave(L_GPU);
    int retired=gpu_poll_locked();
    spin_unlock_irqrestore(L_GPU,irq);
    gpu_notify(retired);
}
void v3d_irq_start(void) {
    if(!v3d_up())return;
    gic_set_target(V3D_IRQ_ID,1); // remain on chore core 0, not foreground core 1
    gic_enable(V3D_IRQ_ID,0xA0);
}
void v3d_irq(void) {
    if(!up)return;
    uint64_t irq=spin_lock_irqsave(L_GPU);
    uint32_t core=core_rd(V3D_CTL_INT_STS),hub=hub_rd(V3D_HUB_INT_STS);
    ++gpu_irq_count;
    // Consume faults/overflow before acknowledging their status. Acknowledge
    // before starting the next FIFO entry, so its completion cannot be lost.
    int error=gpu_service();if(error)gpu_abort(error);
    core_wr(V3D_CTL_INT_CLR,core&~INT_OUTOMEM);hub_wr(V3D_HUB_INT_CLR,hub);
    int retired=gpu_poll_locked();gpu_irq_retired+=retired;
    spin_unlock_irqrestore(L_GPU,irq);
    gpu_notify(retired); // never take the worker wait lock while holding L_GPU
}
int v3d_submit_cl_async(const struct v3d_submit_cl *s,uint32_t timeout_ms,uint64_t *ticket) {
    return v3d_submit_cl_async_bos(s,timeout_ms,ticket,0,0);
}
int v3d_submit_cl_async_bos(const struct v3d_submit_cl *s,uint32_t timeout_ms,uint64_t *ticket,
                            const uint32_t *handles,uint32_t count) {
    if(!v3d_up())return -10;
    uint64_t irq=spin_lock_irqsave(L_GPU);
    int retired=gpu_poll_locked();
    uint64_t before=gpu_queue.issued;
    int r=v3d_queue_admit(&gpu_queue,s,0,(uint64_t)timeout_ms*1000,ticket);
    if(gpu_queue.issued!=before)gpu_note_cl(gpu_queue.issued,s,handles,count);
    gpu_observe();spin_unlock_irqrestore(L_GPU,irq);
    gpu_notify(retired);
    return r;
}
int v3d_wait_ticket(uint64_t ticket,uint64_t timeout_us) {
    uint64_t start=gpu_now_us(),t0=read_cntpct();
    for(;;) {
        uint64_t irq=spin_lock_irqsave(L_GPU);
        int retired=gpu_poll_locked();
        int r=v3d_queue_status(&gpu_queue,ticket);
        spin_unlock_irqrestore(L_GPU,irq);
        gpu_notify(retired);
        if(r!=1){smp_idle_since(t0);return r;}   /* waiting on the GPU is not CPU work (clock governor) */
        if(timeout_us!=UINT64_MAX && gpu_now_us()-start>=timeout_us){smp_idle_since(t0);return 1;}
        __asm__ volatile("yield");
    }
}
int v3d_submit_csd_async_bos(const struct v3d_submit_csd *s,uint32_t timeout_ms,uint64_t *ticket,
                             const uint32_t *handles,uint32_t count) {
    if(!v3d_up())return -10;
    uint64_t irq=spin_lock_irqsave(L_GPU);
    int retired=gpu_poll_locked();
    uint64_t before=gpu_queue.issued;
    int r=v3d_queue_admit(&gpu_queue,s,1,(uint64_t)timeout_ms*1000,ticket);
    if(gpu_queue.issued!=before)gpu_note_csd(gpu_queue.issued,s,handles,count);
    gpu_observe();spin_unlock_irqrestore(L_GPU,irq);gpu_notify(retired);return r;
}
int v3d_submit_csd_async(const struct v3d_submit_csd *s,uint32_t timeout_ms,uint64_t *ticket) {
    return v3d_submit_csd_async_bos(s,timeout_ms,ticket,0,0);
}
void v3d_wait_idle(void) {
    uint64_t start=0,t0=read_cntpct();
    for(;;) {
        uint64_t irq=spin_lock_irqsave(L_GPU);
        int retired=gpu_poll_locked();
        int idle=!gpu_queue.count && gpu_queue.engine.phase==V3D_CL_IDLE;
        /* Diagnostic: time callers (BO frees) spend draining a busy FIFO. */
        if(idle && start)v3d_js_drain(&job_stats,0,gpu_now_us()-start);
        spin_unlock_irqrestore(L_GPU,irq);
        gpu_notify(retired);
        if(idle){smp_idle_since(t0);return;}
        if(!start)start=gpu_now_us();
        __asm__ volatile("yield");
    }
}
int v3d_submit_cl(const struct v3d_submit_cl *s,uint32_t timeout_ms) {
    uint64_t ticket;
    for(;;) {
        int r=v3d_submit_cl_async(s,timeout_ms,&ticket);
        if(r!=-11) {if(r)return r;break;}
        v3d_wait_idle();
    }
    return v3d_wait_ticket(ticket,UINT64_MAX);
}

int v3d_init(void)
{
    vlog("v3d: power on (fw domain 11, clock 5)");
    if (power_on()) return 0;

    vlog("v3d: reading ident registers");
    ident[0] = hub_rd(V3D_HUB_UIFCFG);
    ident[1] = hub_rd(V3D_HUB_IDENT1);
    ident[2] = hub_rd(V3D_HUB_IDENT2);
    ident[3] = hub_rd(V3D_HUB_IDENT3);
    ident[4] = core_rd(V3D_CTL_IDENT0);
    ident[5] = core_rd(V3D_CTL_IDENT1);
    ident[6] = core_rd(V3D_CTL_IDENT2);
    uint32_t id0 = hub_rd(V3D_HUB_IDENT0);
    vloghex("v3d: HUB IDENT0/1 ", ((uint64_t)id0 << 32) | ident[1]);
    vloghex("v3d: HUB IDENT2/3 ", ((uint64_t)ident[2] << 32) | ident[3]);
    vloghex("v3d: CORE IDENT0/1 ", ((uint64_t)ident[4] << 32) | ident[5]);
    vloghex("v3d: CORE IDENT2 ", ident[6]);

    uint32_t i1 = ident[1], c1 = ident[5];
    unsigned tver = HUB_IDENT1_TVER(i1), rev = HUB_IDENT1_REV(i1);
    unsigned nslc = IDENT1_NSLC(c1), qups = IDENT1_QUPS(c1);
    unsigned mhz = mbox_get_clock(FW_CLK_V3D) / 1000000;
    uint32_t mmu_dbg = hub_rd(V3D_MMU_DEBUG_INFO);
    {
        char line[80];
        int n = 0;
        const char *p;
        #define PUTS(s) for (p = (s); *p && n < 78; ) line[n++] = *p++
        #define PUTD(v) do { char t[12]; int k = 0; unsigned x = (v); \
                             do { t[k++] = (char)('0' + x % 10); x /= 10; } while (x); \
                             while (k && n < 78) line[n++] = t[--k]; } while (0)
        PUTS("V3D "); PUTD(tver); PUTS("."); PUTD(rev);
        PUTS(" . "); PUTD(nslc); PUTS(" slices . "); PUTD(nslc * qups); PUTS(" QPU . ");
        PUTD(IDENT1_NTMU(c1)); PUTS(" TMU . "); PUTD(HUB_IDENT1_NCORES(i1)); PUTS(" core . ");
        PUTD(mhz); PUTS(" MHz . MMU VA "); PUTD(30 + MMU_VA_WIDTH(mmu_dbg));
        PUTS("/PA "); PUTD(30 + MMU_PA_WIDTH(mmu_dbg));
        line[n] = 0;
        vlog(line);
        dbg_pin(0, line);
        #undef PUTS
        #undef PUTD
    }
    {
        static char idl[80];
        const char *h = "0123456789abcdef";
        const uint32_t v[5] = { ident[1], ident[2], ident[3], ident[4], ident[5] };
        const char *lab[5] = { "hub1 ", " hub2 ", " hub3 ", " core0 ", " core1 " };
        int n = 0;
        const char *p = "ident ";
        while (*p) idl[n++] = *p++;
        for (int j = 0; j < 5; j++) {
            for (p = lab[j]; *p; ) idl[n++] = *p++;
            for (int i = 28; i >= 0; i -= 4) idl[n++] = h[(v[j] >> i) & 15];
        }
        idl[n] = 0;
        dbg_pin(4, idl);
    }
    if (tver != 4 || rev != 2 || !(ident[2] & HUB_IDENT2_WITH_MMU)) {
        vlog("v3d: not a V3D 4.2 with MMU, leaving it off");
        return 0;
    }

    // v3d_init_core / v3d_irq_init: whole-cache L2T flushes, clear stale
    // interrupts, unmask what Linux unmasks. The SMP hand-over later enables
    // the core-0 GIC line; polling remains the cache/deadline backstop.
    core_wr(V3D_CTL_L2TFLSTA, 0);
    core_wr(V3D_CTL_L2TFLEND, ~0u);
    core_wr(V3D_CTL_INT_CLR, ~0u);
    hub_wr(V3D_HUB_INT_CLR, ~0u);
    uint32_t core_irqs = INT_OUTOMEM | INT_FLDONE | INT_FRDONE | INT_CSDDONE | INT_GMPV;
    uint32_t hub_irqs = HUB_INT_MMU_WRV | HUB_INT_MMU_PTI | HUB_INT_MMU_CAP | HUB_INT_TFUC;
    core_wr(V3D_CTL_INT_MSK_SET, ~core_irqs);
    core_wr(V3D_CTL_INT_MSK_CLR, core_irqs);
    hub_wr(V3D_HUB_INT_MSK_SET, ~hub_irqs);
    hub_wr(V3D_HUB_INT_MSK_CLR, hub_irqs);

    vloghex("v3d: MMU setup, page table at ", (uintptr_t)pt);
    int r = mmu_init();
    if (r) { vlogdec("v3d: MMU flush timed out ", r); return 0; }
    if (v3d_bo_create(&ovf, OVF_BYTES)) return 0;
    for (int i = 0; i < V3D_POOL_ARENAS; i++)
        vloghex("v3d: MMU on, pool VA ", ((uint64_t)(uintptr_t)arenas[i].base << 32) | arenas[i].bytes);
    up = 1;
    return 1;
}

// ---------------------------------------------------------------------------
// Demo: render-only GPU work. Each job is exactly what Mesa's gallium driver
// emits for a glClear() of a single RGBA8 colour buffer: a binner CL with no
// draws (tile lists initialised, nothing binned) and a render CL that clears
// every tile and stores it to a raster buffer. The buffer is an HVS plane.

#define DEMO_W      256
#define DEMO_H      256
#define DEMO_STRIDE (DEMO_W * 4)
#define TILE        64                      // 1 RT, 32bpp, no MSAA (v3d_choose_tile_size)

#ifndef V3D_TRIANGLE
#define V3D_TRIANGLE 1                      // M4 first-triangle job (after the clears)
#endif

static struct v3d_bo bcl_bo, rcl_bo, gen_bo, talloc_bo, tstate_bo, out_bo;
static int demo_ok, readback_good;
static uint32_t demo_frame;

static int clear_job(uint32_t dst, uint32_t w, uint32_t h, uint32_t stride, uint32_t color)
{
    uint32_t tx = (w + TILE - 1) / TILE, ty = (h + TILE - 1) / TILE;
    struct v3d_cl bcl, rcl, gen;
    cl_init(&bcl, bcl_bo.map, bcl_bo.offset, bcl_bo.size);
    cl_init(&rcl, rcl_bo.map, rcl_bo.offset, rcl_bo.size);
    cl_init(&gen, gen_bo.map, gen_bo.offset, gen_bo.size);

    // --- binner CL: v3dX(start_binning) + bcl_epilogue ---
    cl_emit(&bcl, NUMBER_OF_LAYERS, l) { l.number_of_layers = 1; }
    cl_emit(&bcl, TILE_BINNING_MODE_CFG, c) {
        c.width_in_pixels = w;
        c.height_in_pixels = h;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
        c.tile_allocation_initial_block_size = TILE_ALLOCATION_INITIAL_BLOCK_SIZE_128B;
        c.tile_allocation_block_size = TILE_ALLOCATION_BLOCK_SIZE_64B;
    }
    cl_emit(&bcl, FLUSH_VCD_CACHE, f);
    cl_emit(&bcl, OCCLUSION_QUERY_COUNTER, q);
    cl_emit(&bcl, START_TILE_BINNING, b);
    cl_emit(&bcl, FLUSH, f);

    // --- generic per-tile list (v3d_rcl_emit_generic_per_tile_list) ---
    uint32_t gen_start = cl_addr(&gen);
    cl_emit(&gen, TILE_COORDINATES_IMPLICIT, t);
    cl_emit(&gen, END_OF_LOADS, e);
    cl_emit(&gen, PRIM_LIST_FORMAT, p) { p.primitive_type = LIST_TRIANGLES; }
    cl_emit(&gen, SET_INSTANCEID, s) { s.instance_id = 0; }
    cl_emit(&gen, BRANCH_TO_IMPLICIT_TILE_LIST, b);
    cl_emit(&gen, STORE_TILE_BUFFER_GENERAL, st) {
        st.buffer_to_store = RENDER_TARGET_0;
        st.address = dst;
        st.output_image_format = V3D_OUTPUT_IMAGE_FORMAT_RGBA8;
        st.memory_format = V3D_MEMORY_FORMAT_RASTER;
        st.height_in_ub_or_stride = stride;
        st.decimate_mode = V3D_DECIMATE_MODE_SAMPLE_0;
    }
    cl_emit(&gen, CLEAR_TILE_BUFFERS, c) { c.clear_z_stencil_buffer = 1; c.clear_all_render_targets = 1; }
    cl_emit(&gen, END_OF_TILE_MARKER, e);
    cl_emit(&gen, RETURN_FROM_SUB_LIST, r);
    uint32_t gen_end = cl_addr(&gen);

    // --- render CL: v3dX(emit_rcl) ---
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COMMON, c) {
        c.early_z_disable = 1;
        c.image_width_pixels = w;
        c.image_height_pixels = h;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1, c) {
        c.clear_color_low_32_bits = color;       // RGBA8 internal: byte 0 = R channel
        c.clear_color_next_24_bits = 0;
        c.render_target_number = 0;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COLOR, c) {
        c.render_target_0_internal_bpp = V3D_INTERNAL_BPP_32;
        c.render_target_0_internal_type = V3D_INTERNAL_TYPE_8;
        c.render_target_0_clamp = V3D_RENDER_TARGET_CLAMP_NONE;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES, c) {
        c.z_clear_value = 1.0f;
        c.stencil_clear_value = 0;
    }
    cl_emit(&rcl, TILE_LIST_INITIAL_BLOCK_SIZE, c) {
        c.use_auto_chained_tile_lists = 1;
        c.size_of_first_block_in_chained_tile_lists = TILE_ALLOCATION_BLOCK_SIZE_128B;
    }
    cl_emit(&rcl, MULTICORE_RENDERING_TILE_LIST_SET_BASE, l) { l.address = talloc_bo.offset; }
    cl_emit(&rcl, MULTICORE_RENDERING_SUPERTILE_CFG, c) {
        c.number_of_bin_tile_lists = 1;
        c.total_frame_width_in_tiles = tx;
        c.total_frame_height_in_tiles = ty;
        c.supertile_width_in_tiles = 1;
        c.supertile_height_in_tiles = 1;
        c.total_frame_width_in_supertiles = tx;
        c.total_frame_height_in_supertiles = ty;
    }
    // initial clear + GFXH-1742 workaround (two dummy stores)
    for (int i = 0; i < 2; i++) {
        cl_emit(&rcl, TILE_COORDINATES, t) { t.tile_column_number = 0; t.tile_row_number = 0; }
        cl_emit(&rcl, END_OF_LOADS, e);
        cl_emit(&rcl, STORE_TILE_BUFFER_GENERAL, st) { st.buffer_to_store = NONE; }
        if (i == 0)
            cl_emit(&rcl, CLEAR_TILE_BUFFERS, c) { c.clear_z_stencil_buffer = 1; c.clear_all_render_targets = 1; }
        cl_emit(&rcl, END_OF_TILE_MARKER, e);
    }
    cl_emit(&rcl, FLUSH_VCD_CACHE, f);
    cl_emit(&rcl, START_ADDRESS_OF_GENERIC_TILE_LIST, g) { g.start = gen_start; g.end = gen_end; }
    for (uint32_t y = 0; y < ty; y++)
        for (uint32_t x = 0; x < tx; x++)
            cl_emit(&rcl, SUPERTILE_COORDINATES, c) {
                c.column_number_in_supertiles = x;
                c.row_number_in_supertiles = y;
            }
    cl_emit(&rcl, END_OF_RENDERING, e);

    if (bcl.overflow || rcl.overflow || gen.overflow) { vlog("v3d: CL overflow"); return -20; }

    struct v3d_submit_cl s = {
        .bcl_start = bcl.va, .bcl_end = cl_addr(&bcl),
        .rcl_start = rcl.va, .rcl_end = cl_addr(&rcl),
        .qma = talloc_bo.offset, .qms = talloc_bo.size,
        .qts = tstate_bo.offset,
    };
    return v3d_submit_cl(&s, 100);
}


// ---------------------------------------------------------------------------
// M4: first triangle. A bin + render job that mirrors, packet for packet,
// what Mesa's v3dv emits for one vkCmdDraw(3) of a vec2-position/vec3-colour
// triangle into a 256x256 B8G8R8A8 linear image (reference dump made on the
// dev PC, see tools/v3d-ref). Shaders and uniform streams are Mesa's
// compiler output (v3d_tri_shaders.h); only addresses are ours.

#define TRI_W 256
#define TRI_H 256
#define TRI_STRIDE (TRI_W * 4)

static struct v3d_bo t_code, t_unif, t_attrdef, t_vb, t_rec, t_bcl, t_rcl, t_gen,
                     t_talloc, t_tsda, t_out;
static int tri_ok;
static uint32_t tri_frame;
static uint32_t tri_cs_off, tri_fs_off;          // byte offsets in t_code

static void tri_vertices(uint32_t frame)
{
    // pos (x,y) in clip space + rgb, stride 20 bytes; spun about the centre
    static const float base[3][2] = { { 0.0f, -0.8f }, { 0.8f, 0.8f }, { -0.8f, 0.8f } };
    static const float col[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    int a = (int)(frame & 255);
    float sn = sine[a] / 1000.0f, cs = sine[(a + 64) & 255] / 1000.0f;
    volatile float *v = t_vb.map;
    for (int i = 0; i < 3; i++) {
        float x = base[i][0] * 0.85f, y = base[i][1] * 0.85f;
        v[i * 5 + 0] = x * cs - y * sn;
        v[i * 5 + 1] = x * sn + y * cs;
        v[i * 5 + 2] = col[i][0];
        v[i * 5 + 3] = col[i][1];
        v[i * 5 + 4] = col[i][2];
    }
}

static int tri_setup(void)
{
    if (v3d_bo_create(&t_code, 4096) || v3d_bo_create(&t_unif, 4096) ||
        v3d_bo_create(&t_attrdef, 4096) || v3d_bo_create(&t_vb, 4096) ||
        v3d_bo_create(&t_rec, 4096) || v3d_bo_create(&t_bcl, 4096) ||
        v3d_bo_create(&t_rcl, 4096) || v3d_bo_create(&t_gen, 4096) ||
        v3d_bo_create(&t_talloc, 16384) || v3d_bo_create(&t_tsda, 4096) ||
        v3d_bo_create(&t_out, TRI_H * TRI_STRIDE))
        return -1;
    // shader code: VS, CS, FS back to back (8-byte instructions)
    volatile uint64_t *c = t_code.map;
    uint32_t n = 0;
    for (uint32_t i = 0; i < sizeof(tri_vs_code) / 8; i++) c[n++] = tri_vs_code[i];
    tri_cs_off = n * 8;
    for (uint32_t i = 0; i < sizeof(tri_cs_code) / 8; i++) c[n++] = tri_cs_code[i];
    tri_fs_off = n * 8;
    for (uint32_t i = 0; i < sizeof(tri_fs_code) / 8; i++) c[n++] = tri_fs_code[i];
    // uniforms: VS stream at +0, CS stream after it (the FS reads none)
    volatile uint32_t *u = t_unif.map;
    for (uint32_t i = 0; i < 15; i++) u[i] = tri_vs_unif[i];
    for (uint32_t i = 0; i < 10; i++) u[15 + i] = tri_cs_unif[i];
    // default attribute values: (0, 0, 0, 1) for each of 16 attributes
    volatile uint32_t *d = t_attrdef.map;
    for (int i = 0; i < 16; i++) { d[i * 4] = 0; d[i * 4 + 1] = 0; d[i * 4 + 2] = 0; d[i * 4 + 3] = 0x3f800000u; }
    // shader state record + 2 attribute records (record 64-byte aligned:
    // the GL_SHADER_STATE packet keeps the attribute count in the low bits)
    uint8_t *r = t_rec.map;
    struct V3D42_GL_SHADER_STATE_RECORD rec = {
        .enable_clipping = 1,
        .fragment_shader_uses_real_pixel_centre_w_in_addition_to_centroid_w2 = 1,
        .disable_implicit_point_line_varyings = 1,
        .number_of_varyings_in_fragment_shader = 3,
        .coordinate_shader_output_vpm_segment_size = 1,
        .coordinate_shader_input_vpm_segment_size = 1,
        .min_coord_shader_input_segments_required_in_play = 1,
        .vertex_shader_output_vpm_segment_size = 1,
        .vertex_shader_input_vpm_segment_size = 1,
        .min_vertex_shader_input_segments_required_in_play = 1,
        .address_of_default_attribute_values = t_attrdef.offset,
        .fragment_shader_4_way_threadable = 1,
        .fragment_shader_propagate_nans = 1,
        .fragment_shader_code_address = t_code.offset + tri_fs_off,
        .fragment_shader_uniforms_address = t_unif.offset,
        .vertex_shader_4_way_threadable = 1,
        .vertex_shader_start_in_final_thread_section = 1,
        .vertex_shader_propagate_nans = 1,
        .vertex_shader_code_address = t_code.offset,
        .vertex_shader_uniforms_address = t_unif.offset,
        .coordinate_shader_4_way_threadable = 1,
        .coordinate_shader_start_in_final_thread_section = 1,
        .coordinate_shader_propagate_nans = 1,
        .coordinate_shader_code_address = t_code.offset + tri_cs_off,
        .coordinate_shader_uniforms_address = t_unif.offset + 15 * 4,
    };
    V3D42_GL_SHADER_STATE_RECORD_pack(0, r, &rec);
    struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD a0 = {
        .address = t_vb.offset, .vec_size = 2, .type = 2 /* float */,
        .number_of_values_read_by_coordinate_shader = 2,
        .number_of_values_read_by_vertex_shader = 2,
        .stride = 20, .maximum_index = 3,
    };
    struct V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD a1 = {
        .address = t_vb.offset + 8, .vec_size = 3, .type = 2,
        .number_of_values_read_by_coordinate_shader = 0,
        .number_of_values_read_by_vertex_shader = 3,
        .stride = 20, .maximum_index = 3,
    };
    V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_pack(0, r + V3D42_GL_SHADER_STATE_RECORD_length, &a0);
    V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_pack(0, r + V3D42_GL_SHADER_STATE_RECORD_length +
                                                V3D42_GL_SHADER_STATE_ATTRIBUTE_RECORD_length, &a1);
    volatile uint32_t *o = t_out.map;
    for (int i = 0; i < TRI_W * TRI_H; i++) o[i] = 0xFF404040u;
    return 0;
}

static int tri_job(uint32_t clear_rgba, int log)
{
    const uint32_t tx = TRI_W / TILE, ty = TRI_H / TILE;
    struct v3d_cl bcl, rcl, gen;
    cl_init(&bcl, t_bcl.map, t_bcl.offset, t_bcl.size);
    cl_init(&rcl, t_rcl.map, t_rcl.offset, t_rcl.size);
    cl_init(&gen, t_gen.map, t_gen.offset, t_gen.size);

    // --- binner CL (v3dv dump order) ---
    cl_emit(&bcl, NUMBER_OF_LAYERS, l) { l.number_of_layers = 1; }
    cl_emit(&bcl, TILE_BINNING_MODE_CFG, c) {
        c.width_in_pixels = TRI_W;
        c.height_in_pixels = TRI_H;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
        c.tile_allocation_initial_block_size = TILE_ALLOCATION_INITIAL_BLOCK_SIZE_128B;
        c.tile_allocation_block_size = TILE_ALLOCATION_BLOCK_SIZE_64B;
    }
    cl_emit(&bcl, FLUSH_VCD_CACHE, f);
    cl_emit(&bcl, START_TILE_BINNING, b);
    cl_emit(&bcl, VCM_CACHE_SIZE, v) {
        v.number_of_16_vertex_batches_for_binning = 4;
        v.number_of_16_vertex_batches_for_rendering = 4;
    }
    cl_emit(&bcl, GL_SHADER_STATE, g) { g.address = t_rec.offset; g.number_of_attribute_arrays = 2; }
    cl_emit(&bcl, CFG_BITS, c) {
        c.enable_forward_facing_primitive = 1;
        c.enable_reverse_facing_primitive = 1;
        c.clockwise_primitives = 1;
        c.line_rasterization = 1;               // perp end caps
        c.depth_test_function = V3D_COMPARE_FUNC_ALWAYS;
        c.direct3d_provoking_vertex = 1;
    }
    cl_emit(&bcl, ZERO_ALL_FLAT_SHADE_FLAGS, z);
    cl_emit(&bcl, ZERO_ALL_NON_PERSPECTIVE_FLAGS, z);
    cl_emit(&bcl, ZERO_ALL_CENTROID_FLAGS, z);
    cl_emit(&bcl, CLIP_WINDOW, c) {
        c.clip_window_left_pixel_coordinate = 0;
        c.clip_window_bottom_pixel_coordinate = 0;
        c.clip_window_width_in_pixels = TRI_W;
        c.clip_window_height_in_pixels = TRI_H;
    }
    cl_emit(&bcl, CLIPPER_XY_SCALING, c) {
        c.viewport_half_width_in_1_256th_of_pixel = TRI_W / 2 * 256.0f;
        c.viewport_half_height_in_1_256th_of_pixel = TRI_H / 2 * 256.0f;
    }
    cl_emit(&bcl, CLIPPER_Z_SCALE_AND_OFFSET, c) {
        c.viewport_z_scale_zc_to_zs = 1.0f;
        c.viewport_z_offset_zc_to_zs = 0.0f;
    }
    cl_emit(&bcl, CLIPPER_Z_MIN_MAX_CLIPPING_PLANES, c) { c.minimum_zw = 0.0f; c.maximum_zw = 1.0f; }
    cl_emit(&bcl, VIEWPORT_OFFSET, c) {
        c.fine_x = TRI_W / 2;
        c.coarse_x = 0;
        c.fine_y = TRI_H / 2;
        c.coarse_y = 0;
    }
    cl_emit(&bcl, OCCLUSION_QUERY_COUNTER, q);
    cl_emit(&bcl, LINE_WIDTH, w) { w.line_width = 1.0f; }
    cl_emit(&bcl, POINT_SIZE, p) { p.point_size = 1.0f; }
    cl_emit(&bcl, SAMPLE_STATE, ss) { ss.mask = 15; ss.coverage = 1.0f; }
    cl_emit(&bcl, COLOR_WRITE_MASKS, m) { m.mask = 0xFFF0; }
    cl_emit(&bcl, VERTEX_ARRAY_PRIMS, d) {
        d.mode = V3D_PRIM_TRIANGLES;
        d.length = 3;
        d.index_of_first_vertex = 0;
    }
    cl_emit(&bcl, FLUSH, f);

    // --- generic per-tile list ---
    uint32_t gen_start = cl_addr(&gen);
    cl_emit(&gen, TILE_COORDINATES_IMPLICIT, t);
    cl_emit(&gen, END_OF_LOADS, e);
    cl_emit(&gen, PRIM_LIST_FORMAT, p) { p.primitive_type = LIST_TRIANGLES; }
    cl_emit(&gen, SET_INSTANCEID, si) { si.instance_id = 0; }
    cl_emit(&gen, BRANCH_TO_IMPLICIT_TILE_LIST, b);
    cl_emit(&gen, STORE_TILE_BUFFER_GENERAL, st) {
        st.buffer_to_store = RENDER_TARGET_0;
        st.address = t_out.offset;
        st.output_image_format = V3D_OUTPUT_IMAGE_FORMAT_RGBA8;
        st.memory_format = V3D_MEMORY_FORMAT_RASTER;
        st.clear_buffer_being_stored = 1;
        st.r_b_swap = 1;                         // B8G8R8A8 in memory = HVS XRGB
        st.height_in_ub_or_stride = TRI_STRIDE;
        st.decimate_mode = V3D_DECIMATE_MODE_SAMPLE_0;
    }
    cl_emit(&gen, END_OF_TILE_MARKER, e);
    cl_emit(&gen, RETURN_FROM_SUB_LIST, r);
    uint32_t gen_end = cl_addr(&gen);

    // --- render CL ---
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COMMON, c) {
        c.early_z_disable = 1;
        c.image_width_pixels = TRI_W;
        c.image_height_pixels = TRI_H;
        c.number_of_render_targets = 1;
        c.maximum_bpp_of_all_render_targets = V3D_INTERNAL_BPP_32;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1, c) {
        c.clear_color_low_32_bits = clear_rgba;  // byte 0 = R
        c.render_target_number = 0;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_COLOR, c) {
        c.render_target_0_internal_bpp = V3D_INTERNAL_BPP_32;
        c.render_target_0_internal_type = V3D_INTERNAL_TYPE_8;
        c.render_target_0_clamp = V3D_RENDER_TARGET_CLAMP_NONE;
    }
    cl_emit(&rcl, TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES, c) { c.z_clear_value = 1.0f; }
    cl_emit(&rcl, TILE_LIST_INITIAL_BLOCK_SIZE, c) {
        c.use_auto_chained_tile_lists = 1;
        c.size_of_first_block_in_chained_tile_lists = TILE_ALLOCATION_BLOCK_SIZE_128B;
    }
    cl_emit(&rcl, MULTICORE_RENDERING_SUPERTILE_CFG, c) {
        c.number_of_bin_tile_lists = 1;
        c.total_frame_width_in_tiles = tx;
        c.total_frame_height_in_tiles = ty;
        c.supertile_width_in_tiles = 1;
        c.supertile_height_in_tiles = 1;
        c.total_frame_width_in_supertiles = tx;
        c.total_frame_height_in_supertiles = ty;
    }
    for (int i = 0; i < 2; i++) {
        cl_emit(&rcl, TILE_COORDINATES, t) { t.tile_column_number = 0; t.tile_row_number = 0; }
        cl_emit(&rcl, END_OF_LOADS, e);
        cl_emit(&rcl, STORE_TILE_BUFFER_GENERAL, st) { st.buffer_to_store = NONE; }
        if (i == 0)
            cl_emit(&rcl, CLEAR_TILE_BUFFERS, c) { c.clear_z_stencil_buffer = 1; c.clear_all_render_targets = 1; }
        cl_emit(&rcl, END_OF_TILE_MARKER, e);
    }
    cl_emit(&rcl, FLUSH_VCD_CACHE, f);
    cl_emit(&rcl, MULTICORE_RENDERING_TILE_LIST_SET_BASE, l) { l.address = t_talloc.offset; }
    cl_emit(&rcl, START_ADDRESS_OF_GENERIC_TILE_LIST, g) { g.start = gen_start; g.end = gen_end; }
    for (uint32_t y = 0; y < ty; y++)
        for (uint32_t x = 0; x < tx; x++)
            cl_emit(&rcl, SUPERTILE_COORDINATES, c) {
                c.column_number_in_supertiles = x;
                c.row_number_in_supertiles = y;
            }
    cl_emit(&rcl, END_OF_RENDERING, e);

    if (bcl.overflow || rcl.overflow || gen.overflow) { vlog("v3d: tri CL overflow"); return -20; }
    if (log) {
        // Mesa's lists for the same draw: BCL 0x6c, RCL 0x97, generic 0x1a bytes
        vloghex("v3d: tri CL bytes bcl/rcl/gen ",
                ((uint64_t)cl_offset(&bcl) << 32) | (cl_offset(&rcl) << 16) | cl_offset(&gen));
    }
    struct v3d_submit_cl s = {
        .bcl_start = bcl.va, .bcl_end = cl_addr(&bcl),
        .rcl_start = rcl.va, .rcl_end = cl_addr(&rcl),
        .qma = t_talloc.offset, .qms = t_talloc.size,
        .qts = t_tsda.offset,
    };
    return v3d_submit_cl(&s, 100);
}

static void tri_init(void)
{
    if (tri_setup()) { vlog("v3d: tri BO alloc failed"); return; }
    tri_vertices(0);
    vlog("v3d: submit first triangle (bin + render, Mesa shaders)");
    uint64_t t0 = read_cntpct();
    int r = tri_job(0xFF190D0Fu, 1);
    uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
    if (r) { jobs_bad++; vlogdec("v3d: triangle job failed ", r); return; }
    jobs_ok++;
    volatile uint32_t *o = t_out.map;
    // centre pixel is inside the triangle; a corner is clear colour
    uint32_t centre = o[(TRI_H / 2) * TRI_W + TRI_W / 2], corner = o[0];
    uint32_t lit = 0;
    for (int i = 0; i < TRI_W * TRI_H; i++) if ((o[i] & 0xFFFFFF) != (corner & 0xFFFFFF)) lit++;
    vloghex("v3d: tri pixels centre/corner ", ((uint64_t)centre << 32) | corner);
    vlogdec("v3d: tri covered pixels ", (long)lit);
    vlogdec("v3d: tri job us ", (long)us);
    {
        static char tl[80];
        const char *h = "0123456789abcdef";
        int n = 0;
        const char *p = "TRIANGLE: covered px ";
        while (*p) tl[n++] = *p++;
        char t[12]; int k = 0; uint32_t x = lit;
        do { t[k++] = (char)('0' + x % 10); x /= 10; } while (x);
        while (k) tl[n++] = t[--k];
        p = "  centre "; while (*p) tl[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) tl[n++] = h[(centre >> i) & 15];
        p = "  clear "; while (*p) tl[n++] = *p++;
        for (int i = 28; i >= 0; i -= 4) tl[n++] = h[(corner >> i) & 15];
        tl[n] = 0;
        dbg_pin(3, tl);
    }
    tri_ok = lit > 0;
    if (fb_hvs_active())
        hvs_set_overlay(1, t_out.map, TRI_W, TRI_H, TRI_STRIDE, (int)width - 2 * TRI_W - 96, 64);
}

static void tri_frame_step(void)
{
    if (!tri_ok || !v3d_up()) return;
    tri_vertices(++tri_frame);
    if (tri_job(0xFF190D0Fu, 0) == 0) jobs_ok++;
    else jobs_bad++;
}

static void quadrant(int q, uint32_t *dst_va, volatile uint32_t **dst_cpu)
{
    uint32_t off = (uint32_t)((q >> 1) * (DEMO_H / 2) * DEMO_STRIDE + (q & 1) * (DEMO_W / 2) * 4);
    *dst_va = out_bo.offset + off;
    *dst_cpu = (volatile uint32_t *)((uint8_t *)out_bo.map + off);
}

static void status_line(void)
{
    char line[96];
    int n = 0;
    const char *p = "V3D jobs ok ";
    while (*p) line[n++] = *p++;
    char t[12]; int k = 0; uint32_t x = jobs_ok;
    do { t[k++] = (char)('0' + x % 10); x /= 10; } while (x);
    while (k) line[n++] = t[--k];
    p = "  failed "; while (*p) line[n++] = *p++;
    x = jobs_bad;
    do { t[k++] = (char)('0' + x % 10); x /= 10; } while (x);
    while (k) line[n++] = t[--k];
    p = "  (clear + triangle jobs; boot readback "; while (*p) line[n++] = *p++;
    line[n++] = (char)('0' + readback_good);
    p = "/4 ok)"; while (*p) line[n++] = *p++;
    line[n] = 0;
    dbg_pin(1, line);
}

void v3d_demo_init(void)
{
    if (!v3d_up()) return;
    if (v3d_bo_create(&bcl_bo, 4096) || v3d_bo_create(&rcl_bo, 4096) ||
        v3d_bo_create(&gen_bo, 4096) || v3d_bo_create(&talloc_bo, 64 * 1024) ||
        v3d_bo_create(&tstate_bo, 16 * 256) || v3d_bo_create(&out_bo, DEMO_H * DEMO_STRIDE)) {
        vlog("v3d: demo BO alloc failed");
        return;
    }
    // CPU pre-fill: mid grey. Anything the GPU does not write stays grey.
    volatile uint32_t *o = out_bo.map;
    for (int i = 0; i < DEMO_W * DEMO_H; i++) o[i] = 0xFF404040u;

    // Four jobs, one per quadrant (XRGB words as the HVS reads them).
    static const uint32_t cols[4] = { 0xFFE43B6Bu, 0xFF00C2A8u, 0xFFF2C14Eu, 0xFF3A6EE8u };
    int good = 0;
    for (int q = 0; q < 4; q++) {
        uint32_t va; volatile uint32_t *cpu;
        quadrant(q, &va, &cpu);
        vlogdec("v3d: submit clear job, quadrant ", q);
        uint64_t t0 = read_cntpct();
        int r = clear_job(va, DEMO_W / 2, DEMO_H / 2, DEMO_STRIDE, cols[q]);
        uint64_t us = (read_cntpct() - t0) * 1000000ULL / read_cntfrq();
        if (r) { jobs_bad++; vlogdec("v3d: job failed ", r); break; }
        jobs_ok++;
        uint32_t a = cpu[0], b = cpu[(DEMO_H / 2 - 1) * DEMO_W + DEMO_W / 2 - 1];
        vloghex("v3d: job done, pixels first/last ", ((uint64_t)a << 32) | b);
        vlogdec("v3d:   job time us ", (long)us);
        if (((a ^ cols[q]) | (b ^ cols[q])) & 0x00FFFFFFu) vlog("v3d:   pixel MISMATCH");
        else good++;
    }
    vlogdec("v3d: quadrants verified by CPU readback: ", good);
    readback_good = good;
    status_line();
    demo_ok = good == 4;
    if (fb_hvs_active()) {
        hvs_set_overlay(0, out_bo.map, DEMO_W, DEMO_H, DEMO_STRIDE, (int)width - DEMO_W - 64, 64);
        vlog("v3d: output buffer shown as HVS plane");
    }
#if V3D_TRIANGLE
    if (demo_ok) tri_init();
#endif
}

// Once per frame: re-clear one quadrant with a colour that cycles, so the
// plane shows the GPU running jobs continuously.
void v3d_demo_frame(void)
{
    if (!demo_ok || !v3d_up()) return;
    uint32_t f = demo_frame++;
    int q = (int)(f & 3);
    uint32_t phase = (f >> 2) & 255, tri = phase < 128 ? phase * 2 : (255 - phase) * 2;
    uint32_t col;
    switch (q) {
    case 0:  col = 0xFF000000u | (tri << 16) | (0x30u << 8) | (255 - tri); break;
    case 1:  col = 0xFF000000u | (0x20u << 16) | (tri << 8) | 0xA0u; break;
    case 2:  col = 0xFF000000u | (0xF0u << 16) | ((255 - tri) << 8) | 0x30u; break;
    default: col = 0xFF000000u | (tri << 16) | (tri << 8) | tri; break;
    }
    uint32_t va; volatile uint32_t *cpu;
    quadrant(q, &va, &cpu);
    if (clear_job(va, DEMO_W / 2, DEMO_H / 2, DEMO_STRIDE, col) == 0) jobs_ok++;
    else jobs_bad++;
#if V3D_TRIANGLE
    tri_frame_step();
#endif
    if ((f & 63) == 0 || !v3d_up()) status_line();
}

// Performance overlay (perf_overlay_sys.c): cumulative software-observed phase
// time and completed jobs, plus pool use. Not hardware timestamp queries.
int v3d_perf_counters(uint64_t us[4],uint64_t *jobs,uint32_t *pool_used,uint32_t *pool_size) {
    if(!v3d_up())return 0;
    uint64_t values[V3D_OBS_COUNT];
    uint32_t bytes[V3D_POOL_ARENAS],used[V3D_POOL_ARENAS],arena_peak[V3D_POOL_ARENAS],peak;
    uint64_t irq=spin_lock_irqsave(L_GPU);
    v3d_phase_snapshot(&phase_stats,gpu_now_us(),values);
    *jobs=phase_stats.cl_jobs+phase_stats.csd_jobs;
    v3d_pool_stats(bytes,used,arena_peak,&peak);
    spin_unlock_irqrestore(L_GPU,irq);
    us[0]=values[V3D_OBS_BIN];us[1]=values[V3D_OBS_RENDER];us[2]=values[V3D_OBS_COMPUTE];
    us[3]=values[V3D_OBS_TMU_CLEAN]+values[V3D_OBS_L2_CLEAN];
    *pool_used=*pool_size=0;
    for(int i=0;i<V3D_POOL_ARENAS;i++){*pool_used+=used[i];*pool_size+=bytes[i];}
    return 1;
}
uint32_t v3d_core_clock_hz(void) {
    if(!v3d_up())return 0;
    uint64_t irq=spin_irq_save();
    uint32_t clock=mbox_get_clock(FW_CLK_V3D);
    spin_irq_restore(irq);
    return clock;
}
#else
int  v3d_init(void) { return 0; }
int  v3d_up(void) { return 0; }
int v3d_perf_json(char *out,int n) { if(n<=0)return 0;int k=snprintf(out,n,"{\"up\":false}");return k<n?k:n-1; }
int v3d_perf_counters(uint64_t us[4],uint64_t *jobs,uint32_t *pool_used,uint32_t *pool_size) { (void)us;(void)jobs;(void)pool_used;(void)pool_size;return 0; }
uint32_t v3d_core_clock_hz(void) { return 0; }
void v3d_demo_init(void) {}
void v3d_demo_frame(void) {}
#endif
