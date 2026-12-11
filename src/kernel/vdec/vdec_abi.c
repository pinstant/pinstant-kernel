// vdec_abi.c - the program-facing HEVC decoder (ABI rc9 entries 116..119:
// vdec_open / vdec_close / vdec_submit / vdec_poll). See vdec_abi.h.
//
// The program builds each picture's job (MoonStream core/rpivid_cmd.c):
// a phase-1 command FIFO, relocations for the bitstream pointer, and the
// phase-2 register set. Every address in it is a BO handle + byte offset;
// this file turns them into physical addresses and checks that whatever
// the block will read or write stays inside that BO:
//   - the bitstream (RPI_BFBASE reloc): offset + the RPI_BFNUM length that
//     follows it in the FIFO;
//   - picture planes (output Y/C, the 16 reference Y/C): SAND128 columns,
//     (columns - 1) * column stride + rows * 128, from RPI_FRAMESIZE;
//   - collocated MV buffers (MV/COL): stride * (align64(height) / 16).
// PIN_VDEC_REG_LEN marks a stride register: its value is a byte length,
// written to the block in 64-byte units ((len + 63) >> 6), and used for the
// extent check of the address register it pairs with.
// Phase-1 commands are limited to the slice/tile/table registers; the
// address registers the driver owns (PU/coeff/FIFO) are refused.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "vdec_abi.h"

#if USE_VDEC

#include <string.h>
#include "rpivid.h"
#include "../pin_abi.h"
#include "../dbg.h"

static void *g_owner;               // struct prog * that opened it, 0 = free
static int g_pending = 1;           // RPIVID_BUSY while a job runs; else its stored result (1 = none)
static int g_running;
static uint32_t g_p1, g_p2;
static uint32_t g_max_w, g_max_h;
static uint32_t g_bos[2 + 16 * 2 + 4];   // handles the running job uses
static uint32_t g_nbos;

#define MAX_RELOC 64
static uint32_t k_reloc_idx[MAX_RELOC];
static uint64_t k_reloc_phys[MAX_RELOC];
static struct rpivid_reg k_p2[96];

static int map_err(int r)
{
    switch (r) {
    case RPIVID_OK: return 0;
    case RPIVID_E_TIMEOUT: return PIN_E_TIMEDOUT;
    case RPIVID_E_DECODE: return PIN_E_IO;
    case RPIVID_E_BUSY: return PIN_E_BUSY;
    case RPIVID_E_NOMEM: return PIN_E_NOMEM;
    case RPIVID_E_NODEV: return PIN_E_NOSYS;
    default: return PIN_E_INVAL;
    }
}

int vdec_abi_open(void *prog, uint32_t codec, uint32_t max_w, uint32_t max_h)
{
    if (codec != PIN_VDEC_HEVC) return PIN_E_INVAL;
    if (!max_w || !max_h || max_w > 4096 || max_h > 4096) return PIN_E_INVAL;
    if (g_owner && g_owner != prog) return PIN_E_BUSY;
    if (!rpivid_up() && rpivid_init()) return PIN_E_NOSYS;
    int r = rpivid_configure(max_w, max_h);
    if (r) return map_err(r);
    g_owner = prog;
    g_max_w = max_w;
    g_max_h = max_h;
    g_running = 0;
    g_pending = 1;
    return 0;
}

int vdec_abi_close(void *prog)
{
    if (!g_owner) return 0;
    if (g_owner != prog) return PIN_E_BUSY;
    rpivid_shutdown();               // waits for a running job
    g_owner = 0;
    g_running = 0;
    g_pending = 1;
    g_nbos = 0;
    return 0;
}

void vdec_abi_release(void *prog)
{
    if (g_owner == prog) vdec_abi_close(prog);
}

// Finish a running job now (its result is kept for vdec_poll).
static void drain(void)
{
    if (!g_running) return;
    int r;
    while ((r = rpivid_poll(&g_p1, &g_p2)) == RPIVID_BUSY)
        ;
    g_pending = r;
    g_running = 0;
}

void vdec_abi_bo_freeing(void *prog, uint32_t handle)
{
    if (g_owner != prog || !g_running) return;
    for (uint32_t i = 0; i < g_nbos; i++)
        if (g_bos[i] == handle) { drain(); return; }
}

static void note_bo(uint32_t h)
{
    for (uint32_t i = 0; i < g_nbos; i++) if (g_bos[i] == h) return;
    if (g_nbos < sizeof g_bos / sizeof g_bos[0]) g_bos[g_nbos++] = h;
}

// phase-2 register classes
enum { R_PLAIN, R_PLANE_Y, R_PLANE_C, R_MV, R_STRIDE };

static int p2_class(uint32_t o, uint32_t *stride_reg)
{
    switch (o) {
    case RPI_OUTYBASE: *stride_reg = RPI_OUTYSTRIDE; return R_PLANE_Y;
    case RPI_OUTCBASE: *stride_reg = RPI_OUTCSTRIDE; return R_PLANE_C;
    case RPI_MVBASE: *stride_reg = RPI_MVSTRIDE; return R_MV;
    case RPI_COLBASE: *stride_reg = RPI_COLSTRIDE; return R_MV;
    case RPI_OUTYSTRIDE: case RPI_OUTCSTRIDE: case RPI_MVSTRIDE: case RPI_COLSTRIDE: return R_STRIDE;
    }
    if (o >= RPI_REF_BASE && o < RPI_REF_BASE + 16 * 16) {
        switch (o & 15) {
        case 0: *stride_reg = o + 4; return R_PLANE_Y;
        case 8: *stride_reg = o + 4; return R_PLANE_C;
        default: return R_STRIDE;
        }
    }
    return R_PLAIN;
}

static int p1_reg_ok(uint32_t reg)
{
    if (reg & 3) return 0;
    if (reg >= 0x1000 && reg < 0x5000) return 1;      // probability / scaling-list / table RAM
    if (reg > RPI_CFSTATUS) return 0;
    return reg != RPI_PUWBASE && reg != RPI_PUWSTRIDE && reg != RPI_COEFFWBASE && reg != RPI_COEFFWSTRIDE &&
           reg != RPI_CFBASE && reg != RPI_CFNUM && reg != RPI_CFSTATUS;
}

int vdec_abi_submit(void *prog, const struct pin_vdec_job *j, vdec_bo_lookup lookup)
{
    if (g_owner != prog) return PIN_E_BADF;
    if (g_running) return PIN_E_BUSY;
    if (!j || j->size < sizeof *j || !j->cmds || !j->n_cmds || j->n_relocs > MAX_RELOC ||
        j->n_regs > sizeof k_p2 / sizeof k_p2[0] || (j->n_regs && !j->regs) || (j->n_relocs && !j->relocs))
        return PIN_E_INVAL;
    const uint32_t *cmds = (const uint32_t *)(uintptr_t)j->cmds;
    const struct pin_vdec_reloc *rl = (const struct pin_vdec_reloc *)(uintptr_t)j->relocs;
    const struct pin_vdec_reg *rg = (const struct pin_vdec_reg *)(uintptr_t)j->regs;
    g_nbos = 0;

    for (uint32_t i = 0; i < j->n_cmds; i++)
        if (!p1_reg_ok(cmds[2 * i])) return PIN_E_INVAL;

    // bitstream relocations: offset + the BFNUM length after it inside the BO
    for (uint32_t k = 0; k < j->n_relocs; k++) {
        uint32_t i = rl[k].cmd_index;
        if (i >= j->n_cmds || cmds[2 * i] != RPI_BFBASE) return PIN_E_INVAL;
        uint64_t phys, size;
        if (lookup(prog, rl[k].bo_handle, &phys, &size)) return PIN_E_BADF;
        uint64_t len = 0;
        for (uint32_t n = i + 1; n < j->n_cmds; n++)
            if (cmds[2 * n] == RPI_BFNUM) { len = cmds[2 * n + 1]; break; }
            else if (cmds[2 * n] == RPI_BFBASE) break;
        if (!len || (uint64_t)rl[k].bo_offset + len > size) return PIN_E_INVAL;
        k_reloc_idx[k] = i;
        k_reloc_phys[k] = phys + rl[k].bo_offset;
        note_bo(rl[k].bo_handle);
    }

    // picture size (RPI_FRAMESIZE = height << 16 | width) for the extent checks
    uint32_t fw = 0, fh = 0;
    for (uint32_t i = 0; i < j->n_regs; i++)
        if (rg[i].offset == RPI_FRAMESIZE) { fw = (uint32_t)rg[i].value & 0xFFFF; fh = (uint32_t)(rg[i].value >> 16) & 0xFFFF; }
    if (!fw || !fh || fw > g_max_w || fh > g_max_h) return PIN_E_INVAL;
    uint64_t rows = (fh + 7) & ~7u, cols = (fw + 127) / 128;

    for (uint32_t i = 0; i < j->n_regs; i++) {
        const struct pin_vdec_reg *g = &rg[i];
        uint32_t sreg = 0;
        int cls = p2_class(g->offset, &sreg);
        k_p2[i].offset = g->offset;
        k_p2[i].flags = 0;
        k_p2[i].value = g->value;
        if (g->flags & PIN_VDEC_REG_LEN) {
            if (cls != R_STRIDE || g->value > 0xFFFFFFFFull) return PIN_E_INVAL;
            k_p2[i].flags = RPIVID_P2_LEN;
            continue;
        }
        if (!(g->flags & PIN_VDEC_REG_ADDR)) {
            if (cls != R_PLAIN) return PIN_E_INVAL;       // addresses and strides must say so
            continue;
        }
        if (cls != R_PLANE_Y && cls != R_PLANE_C && cls != R_MV) return PIN_E_INVAL;
        if (!g->bo_handle) {                              // unused slot (reference / collocated)
            if (g->value) return PIN_E_INVAL;
            k_p2[i].flags = RPIVID_P2_ADDR;
            continue;
        }
        uint64_t phys, size;
        if (lookup(prog, g->bo_handle, &phys, &size)) return PIN_E_BADF;
        uint64_t stride = 0;
        for (uint32_t n = 0; n < j->n_regs; n++)
            if (rg[n].offset == sreg && (rg[n].flags & PIN_VDEC_REG_LEN)) stride = rg[n].value;
        uint64_t extent;
        if (cls == R_MV) extent = stride * ((((uint64_t)fh + 63) & ~63ull) >> 4);
        else extent = (cols - 1) * stride + (cls == R_PLANE_Y ? rows : rows / 2) * 128;
        if (!stride || (g->value & 63) || g->value + extent > size) return PIN_E_INVAL;
        k_p2[i].flags = RPIVID_P2_ADDR;
        k_p2[i].value = phys + g->value;
        note_bo(g->bo_handle);
    }

    struct rpivid_job k = {
        .cmds = cmds, .n_cmds = j->n_cmds, .reloc_idx = k_reloc_idx, .reloc_phys = k_reloc_phys,
        .n_reloc = j->n_relocs, .pic_height_ctbs = j->pic_height_ctbs, .p2 = k_p2, .n_p2 = j->n_regs,
    };
    int r = rpivid_submit(&k, j->timeout_us);
    if (r) return map_err(r);
    g_running = 1;
    g_pending = RPIVID_BUSY;
    return 0;
}

int vdec_abi_poll(void *prog, uint32_t *p1_us, uint32_t *p2_us)
{
    if (g_owner != prog) return PIN_E_BADF;
    if (g_running) {
        int r = rpivid_poll(&g_p1, &g_p2);
        if (r == RPIVID_BUSY) return PIN_E_AGAIN;
        g_pending = r;
        g_running = 0;
    }
    if (g_pending == 1) return PIN_E_INVAL;              // nothing submitted
    int r = g_pending;
    g_pending = 1;
    if (p1_us) *p1_us = g_p1;
    if (p2_us) *p2_us = g_p2;
    return map_err(r);
}

#endif
