// rpivid.c - bare-metal BCM2711 HEVC decoder ("rpivid"), polled. See rpivid.h.
//
// Hardware sequencing (clock, interrupt latch, phase 1 kick through the
// command FIFO, phase-1 status check with PU/coefficient overflow retry,
// phase 2 register load with NUMROWS last) follows Raspberry Pi's Linux
// driver drivers/media/platform/raspberrypi/hevc_dec (hevc_d_hw.c,
// hevc_d_h265.c), Copyright (C) 2020-2024 Raspberry Pi Ltd, GPL-2.0-or-later.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "rpivid.h"

#if USE_VDEC

#include <stddef.h>
#include "../io.h"
#include "../mb.h"
#include "../kernel.h"
#include "../dbg.h"
#include "../v3d.h"

// Block addresses (DT: hevc 0x7eb00000 + 64K, intc 0x7eb10000 + 4K, GIC SPI 98)
#define HEVC_BASE   (PERIPHERAL_BASE + 0x00B00000UL)
#define INTC_BASE   (PERIPHERAL_BASE + 0x00B10000UL)

// ARG_IC_ICTRL (intc + 0)
#define ICTRL_ACTIVE1_INT   (1u << 0)    // latched: phase 1 finished (write 1 clears)
#define ICTRL_ACTIVE1_EN    (1u << 2)
#define ICTRL_ACTIVE1_STAT  (1u << 3)
#define ICTRL_ACTIVE2_INT   (1u << 4)    // latched: phase 2 finished
#define ICTRL_ACTIVE2_EN    (1u << 6)
#define ICTRL_ACTIVE2_STAT  (1u << 7)
#define ICTRL_ZERO_MASK     ((0xFFu << 12) | (1u << 11))   // reserved: write 0

// Firmware clock id for the HEVC block (RPI_FIRMWARE_HEVC_CLK_ID)
#define FW_CLK_HEVC         11
#define TAG_GET_MAX_CLOCK   0x00030004
#define TAG_SET_CLOCK_STATE 0x00038001
#define TAG_SET_CLOCK_RATE  0x00038002

// ARM physical -> the block's bus view, in the 64-byte units the address
// registers take. hevc_dec sits on the "scb" bus, which has no dma-ranges:
// it addresses physical memory 1:1 (NOT the legacy 0xC0000000 alias the
// soc-bus DMA uses - with that, phase 1 read its bitstream from 3 GB up and
// phase 2 hung on the Pi).
#define BUS64(p)  ((uint32_t)((uint64_t)(p) >> 6))

#define FIFO_MAX_CMDS  16384             // 128 KB; one 1080p slice needs ~100,
                                         // scaling lists add ~1016

static int      up;
static uint32_t version, clock_hz;
static struct v3d_bo fifo_bo, pu_bo, coeff_bo;
static uint32_t cfg_w, cfg_h;

static inline void     hw_w(uint32_t off, uint32_t v) { mmio_write((long)(HEVC_BASE + off), v); }
static inline uint32_t hw_r(uint32_t off)             { return mmio_read((long)(HEVC_BASE + off)); }
static inline void     ic_w(uint32_t v)               { mmio_write((long)INTC_BASE, v); }
static inline uint32_t ic_r(void)                     { return mmio_read((long)INTC_BASE); }

static uint32_t us_now(void)
{
    return (uint32_t)(read_cntpct() * 1000000ull / read_cntfrq());
}

// One property-channel call with a single tag of two u32 arguments.
static int fw_clock(uint32_t tag, uint32_t a, uint32_t b, uint32_t *out)
{
    mbox[0] = 8 * 4;
    mbox[1] = MBOX_REQUEST;
    mbox[2] = tag;
    mbox[3] = 8;
    mbox[4] = 0;
    mbox[5] = a;
    mbox[6] = b;
    mbox[7] = MBOX_TAG_LAST;
    if (!mbox_call(MBOX_CH_PROP)) return -1;
    if (out) *out = mbox[6];
    return 0;
}

static void irq_reset(void)
{
    // Enable both latches (edge = 0: falling edge of hevc_activeN, i.e. the
    // phase finished), then clear anything pending. As hevc_d_hw_probe().
    ic_w(ICTRL_ACTIVE1_EN | ICTRL_ACTIVE2_EN);
    uint32_t st = ic_r();
    ic_w(st & ~ICTRL_ZERO_MASK);
}

int rpivid_init(void)
{
    if (up) return 0;
    uint32_t max = 0;
    if (fw_clock(TAG_GET_MAX_CLOCK, FW_CLK_HEVC, 0, &max) || !max) {
        dbg_log("vdec: firmware has no HEVC clock");
        return RPIVID_E_NODEV;
    }
    uint32_t got = 0;
    fw_clock(TAG_SET_CLOCK_STATE, FW_CLK_HEVC, 1, NULL);            // bit0 = on
    fw_clock(TAG_SET_CLOCK_RATE, FW_CLK_HEVC, max, &got);
    clock_hz = got;
    version = hw_r(RPI_VERSION);
    dbg_loghex("vdec: rpivid version ", version);
    dbg_logdec("vdec: clock Hz ", (long)clock_hz);
    if (version == 0 || version == 0xFFFFFFFFu) {
        // Unclocked / unpowered blocks read back 0 (or bus errors as ~0).
        dbg_log("vdec: HEVC block does not answer");
        fw_clock(TAG_SET_CLOCK_STATE, FW_CLK_HEVC, 0, NULL);
        return RPIVID_E_NODEV;
    }
    irq_reset();
    if (v3d_bo_create(&fifo_bo, FIFO_MAX_CMDS * 8)) return RPIVID_E_NOMEM;
    up = 1;
    return 0;
}

int      rpivid_up(void)       { return up; }
uint32_t rpivid_version(void)  { return version; }
uint32_t rpivid_clock_hz(void) { return clock_hz; }

// As Linux hevc_d_round_up_size(): 3 << n or 4 << n, n = ilog2(x), at least 768.
static uint32_t round_up_size(uint32_t x)
{
    unsigned n = 8;
    if (x >= 256) { n = 0; while ((x >> (n + 1)) != 0) n++; }
    return x >= (3u << n) ? 4u << n : 3u << n;
}

static int alloc_bufs(uint32_t pu, uint32_t coeff)
{
    if (pu_bo.map) v3d_bo_free(&pu_bo);
    if (coeff_bo.map) v3d_bo_free(&coeff_bo);
    pu_bo.map = coeff_bo.map = 0;
    if (v3d_bo_create(&pu_bo, pu) || v3d_bo_create(&coeff_bo, coeff)) return RPIVID_E_NOMEM;
    return 0;
}

int rpivid_configure(uint32_t w, uint32_t h)
{
    if (!up) return RPIVID_E_NODEV;
    if (!w || !h || w > 4096 || h > 4096) return RPIVID_E_INVAL;
    if (w == cfg_w && h == cfg_h && pu_bo.map) return 0;
    uint32_t wxh = w * h;
    // as hevc_d_h265_start(): coeff = wxh, PU = wxh / 4, grown on overflow
    int r = alloc_bufs(round_up_size(wxh / 4), round_up_size(wxh));
    if (r) return r;
    cfg_w = w;
    cfg_h = h;
    return 0;
}

// ---- asynchronous job: submit kicks phase 1, poll moves it along ----
#define P2_MAX 96
static struct { uint32_t off, val; } p2_regs[P2_MAX];
static uint32_t n_p2_regs, job_rows, job_cmds, job_timeout_us;
static uint32_t pu_stride, coeff_stride, t_start, t_p1, t_p2;
static uint64_t job_deadline;
static int job_state;               // 0 idle, 1 phase 1, 2 phase 2, 3 done, < 0 failed
static int job_attempt;

static void arm_deadline(void)
{
    job_deadline = read_cntpct() + (uint64_t)read_cntfrq() * job_timeout_us / 1000000;
}

static void kick_p1(void)
{
    pu_stride = (pu_bo.size / job_rows) & ~63u;
    coeff_stride = (coeff_bo.size / job_rows) & ~63u;
    hw_w(RPI_PUWBASE, BUS64(pu_bo.offset));
    hw_w(RPI_PUWSTRIDE, (pu_stride + 63) >> 6);
    hw_w(RPI_COEFFWBASE, BUS64(coeff_bo.offset));
    hw_w(RPI_COEFFWSTRIDE, (coeff_stride + 63) >> 6);
    hw_w(RPI_CFNUM, job_cmds);
    __asm__ volatile("dsb sy" ::: "memory");
    hw_w(RPI_CFBASE, BUS64(fifo_bo.offset));                // starts phase 1
    arm_deadline();
}

static void kick_p2(void)
{
    hw_w(RPI_PURBASE, BUS64(pu_bo.offset));
    hw_w(RPI_PURSTRIDE, (pu_stride + 63) >> 6);
    hw_w(RPI_COEFFRBASE, BUS64(coeff_bo.offset));
    hw_w(RPI_COEFFRSTRIDE, (coeff_stride + 63) >> 6);
    for (uint32_t i = 0; i < n_p2_regs; i++) hw_w(p2_regs[i].off, p2_regs[i].val);
    __asm__ volatile("dsb sy" ::: "memory");
    hw_w(RPI_NUMROWS, job_rows);                            // starts phase 2
    arm_deadline();
}

static int latch_take(uint32_t bit)
{
    uint32_t v = ic_r();
    if (!(v & bit)) return 0;
    ic_w((v & ~ICTRL_ZERO_MASK & ~(ICTRL_ACTIVE1_INT | ICTRL_ACTIVE2_INT)) | bit);   // clear just this latch
    return 1;
}

// hevc_d_h265.c check_status(): 0 ok, > 0 overflow bits, < 0 decode error
static int p1_status(void)
{
    uint32_t cfstatus = hw_r(RPI_CFSTATUS), cfnum = hw_r(RPI_CFNUM);
    uint32_t st = hw_r(RPI_STATUS);
    if (cfstatus == cfnum) return 0;
    st &= RPI_STATUS_PU_EXHAUSTED | RPI_STATUS_COEFF_EXHAUSTED;
    return st ? (int)st : -1;
}

int rpivid_submit(const struct rpivid_job *j, uint32_t timeout_us)
{
    if (!up || !pu_bo.map) return RPIVID_E_NODEV;
    if (job_state == 1 || job_state == 2) return RPIVID_E_BUSY;
    if (!j || !j->cmds || !j->n_cmds || j->n_cmds > FIFO_MAX_CMDS || !j->pic_height_ctbs ||
        j->pic_height_ctbs > 256 || j->n_p2 > P2_MAX) return RPIVID_E_INVAL;

    // Validate the phase-2 set first (nothing touches the HW on error).
    for (uint32_t i = 0; i < j->n_p2; i++) {
        const struct rpivid_reg *g = &j->p2[i];
        uint32_t o = g->offset;
        int ok = (o >= RPI_CONFIG2 && o <= RPI_CURRPOC && o != RPI_STATUS2) ||
                 (o >= RPI_REF_BASE && o < RPI_REF_BASE + 16 * 16);
        if (!ok || (o & 3)) return RPIVID_E_INVAL;
        uint32_t v;
        if (g->flags & RPIVID_P2_ADDR) {
            if (g->value >= 0x40000000ull) return RPIVID_E_INVAL;   // outside the bus window
            v = g->value ? BUS64(g->value) : 0;
        } else if (g->flags & RPIVID_P2_LEN) {
            if (g->value > 0xFFFFFFFFull) return RPIVID_E_INVAL;
            v = (uint32_t)((g->value + 63) >> 6);
        } else {
            v = (uint32_t)g->value;
        }
        p2_regs[i].off = o;
        p2_regs[i].val = v;
    }
    n_p2_regs = j->n_p2;

    // Copy + validate the FIFO. It lives in non-cacheable pool memory, so a
    // plain copy is visible to the block.
    uint32_t *f = (uint32_t *)fifo_bo.map;
    for (uint32_t i = 0; i < j->n_cmds; i++) {
        uint32_t reg = j->cmds[2 * i], val = j->cmds[2 * i + 1];
        if (reg >= 0x8000 || (reg & 3) || reg == RPI_PUWBASE || reg == RPI_PUWSTRIDE || reg == RPI_COEFFWBASE ||
            reg == RPI_COEFFWSTRIDE || reg == RPI_CFBASE || reg == RPI_CFNUM || reg == RPI_CFSTATUS)
            return RPIVID_E_INVAL;
        if (reg == RPI_BFBASE) val = 0xFFFFFFFFu;            // must come from a relocation
        f[2 * i] = reg;
        f[2 * i + 1] = val;
    }
    for (uint32_t k = 0; k < j->n_reloc; k++) {
        uint32_t i = j->reloc_idx[k];
        if (i >= j->n_cmds || f[2 * i] != RPI_BFBASE || j->reloc_phys[k] >= 0x40000000ull) return RPIVID_E_INVAL;
        f[2 * i + 1] = BUS64(j->reloc_phys[k]);
    }
    for (uint32_t i = 0; i < j->n_cmds; i++)
        if (f[2 * i] == RPI_BFBASE && f[2 * i + 1] == 0xFFFFFFFFu) return RPIVID_E_INVAL;

    job_rows = j->pic_height_ctbs;
    job_cmds = j->n_cmds;
    job_timeout_us = timeout_us ? timeout_us : 100000;
    job_attempt = 0;
    t_start = us_now();
    job_state = 1;
    kick_p1();
    return 0;
}

// After a timeout: the block's state for the log (phase-1 status, the
// phase-2 register file as read back, interrupt control).
static void dump_regs(void)
{
    static const uint32_t r[] = { RPI_STATUS, RPI_CFSTATUS, RPI_CFNUM, RPI_PUWSTRIDE, RPI_COEFFWSTRIDE,
        0x8000, 0x8004, 0x8008, 0x800C, 0x8010, 0x8014, 0x8018, 0x801C, 0x8020, 0x8024, 0x8028,
        0x802C, 0x8030, 0x8034, 0x8038, 0x803C, 0x8040, 0x9000, 0x9004, 0x9008, 0x900C };
    char line[72];
    unsigned n = 0;
    static const char hx[] = "0123456789abcdef";
    for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++) {
        if (n == 0) { const char *t = "vdec: reg"; while (*t) line[n++] = *t++; }
        uint32_t o = r[i], v = hw_r(o);
        line[n++] = ' ';
        for (int k = 12; k >= 0; k -= 4) line[n++] = hx[(o >> k) & 15];
        line[n++] = '=';
        for (int k = 28; k >= 0; k -= 4) line[n++] = hx[(v >> k) & 15];
        if (n > 50 || i + 1 == sizeof r / sizeof r[0]) { line[n] = 0; dbg_log(line); n = 0; }
    }
    dbg_loghex("vdec: ictrl ", ic_r());
}

int rpivid_poll(uint32_t *p1_us, uint32_t *p2_us)
{
    if (job_state == 1) {
        if (!latch_take(ICTRL_ACTIVE1_INT)) {
            if (read_cntpct() < job_deadline) return RPIVID_BUSY;
            dbg_log("vdec: phase 1 timed out");
            dump_regs();
            irq_reset();
            job_state = RPIVID_E_TIMEOUT;
            return job_state;
        }
        int st = p1_status();
        if (st != 0) {
            if (st < 0 || job_attempt >= 3) { job_state = RPIVID_E_DECODE; return job_state; }
            uint32_t pu = pu_bo.size, co = coeff_bo.size;
            if (st & RPI_STATUS_PU_EXHAUSTED) pu = round_up_size(pu + 1);
            if (st & RPI_STATUS_COEFF_EXHAUSTED) co = round_up_size(co + 1);
            dbg_logdec("vdec: phase 1 overflow, growing buffers ", st);
            if (alloc_bufs(pu, co)) { job_state = RPIVID_E_NOMEM; return job_state; }
            job_attempt++;
            kick_p1();
            return RPIVID_BUSY;
        }
        t_p1 = us_now();
        job_state = 2;
        kick_p2();
        return RPIVID_BUSY;
    }
    if (job_state == 2) {
        if (!latch_take(ICTRL_ACTIVE2_INT)) {
            if (read_cntpct() < job_deadline) return RPIVID_BUSY;
            dbg_log("vdec: phase 2 timed out");
            dump_regs();
            irq_reset();
            job_state = RPIVID_E_TIMEOUT;
            return job_state;
        }
        t_p2 = us_now();
        job_state = 3;
    }
    if (job_state == 3) {
        if (p1_us) *p1_us = t_p1 - t_start;
        if (p2_us) *p2_us = t_p2 - t_p1;
        job_state = 0;
        return RPIVID_OK;
    }
    if (job_state < 0) { int r = job_state; job_state = 0; return r; }
    return RPIVID_E_INVAL;          // nothing submitted
}

int rpivid_decode(const struct rpivid_job *j, uint32_t timeout_us, uint32_t *p1_us, uint32_t *p2_us)
{
    int r = rpivid_submit(j, timeout_us);
    if (r) return r;
    while ((r = rpivid_poll(p1_us, p2_us)) == RPIVID_BUSY)
        ;
    return r;
}

void rpivid_shutdown(void)
{
    if (!up) return;
    while (rpivid_poll(NULL, NULL) == RPIVID_BUSY)
        ;
    if (pu_bo.map) v3d_bo_free(&pu_bo);
    if (coeff_bo.map) v3d_bo_free(&coeff_bo);
    if (fifo_bo.map) v3d_bo_free(&fifo_bo);
    pu_bo.map = coeff_bo.map = fifo_bo.map = 0;
    cfg_w = cfg_h = 0;
    fw_clock(TAG_SET_CLOCK_STATE, FW_CLK_HEVC, 0, NULL);
    up = 0;
}

#endif /* USE_VDEC */
