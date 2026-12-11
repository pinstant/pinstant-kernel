// rpivid.h - bare-metal driver for the BCM2711 HEVC decoder block ("rpivid",
// "argon"), polled. Gate: USE_VDEC (default 0).
//
// The block decodes one picture in two phases:
//   phase 1  CABAC entropy decode. Driven by a command FIFO of {register,
//            value} pairs (slice/tile setup, probability tables, bitstream
//            pointer) that the HW fetches by DMA. Writes PU and coefficient
//            buffers.
//   phase 2  reconstruction. A fixed register set (output Y/C, 16 reference
//            pictures, POC, frame size, collocated MVs); writes the picture
//            as NV12 "column 128" (SAND128, 8-bit) or SAND30 (10-bit).
// Building the FIFO and the phase-2 values from the parsed bitstream is the
// caller's job (the app, through the vdec ABI). This file only owns the
// hardware: clock, interrupt latch, PU/coefficient buffers, run + wait.
//
// Register map and sequencing follow Raspberry Pi's Linux driver
// drivers/media/platform/raspberrypi/hevc_dec (hevc_d_hw.h, hevc_d_h265.c),
// Copyright (C) 2020-2024 Raspberry Pi Ltd, GPL-2.0-or-later.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef VDEC_RPIVID_H
#define VDEC_RPIVID_H

#include <stdint.h>

#ifndef USE_VDEC
#define USE_VDEC 0
#endif

// --- registers (offsets in the "hevc" block, 0x7eb00000) ---------------
// phase 1
#define RPI_SPS0          0
#define RPI_SPS1          4
#define RPI_PPS           8
#define RPI_SLICE         12
#define RPI_TILESTART     16
#define RPI_TILEEND       20
#define RPI_SLICESTART    24
#define RPI_MODE          28
#define RPI_LEFT0         32
#define RPI_LEFT1         36
#define RPI_LEFT2         40
#define RPI_LEFT3         44
#define RPI_QP            48
#define RPI_CONTROL       52
#define RPI_STATUS        56
#define RPI_VERSION       60
#define RPI_BFBASE        64
#define RPI_BFNUM         68
#define RPI_BFCONTROL     72
#define RPI_BFSTATUS      76
#define RPI_PUWBASE       80
#define RPI_PUWSTRIDE     84
#define RPI_COEFFWBASE    88
#define RPI_COEFFWSTRIDE  92
#define RPI_SLICECMDS     96
#define RPI_BEGINTILEEND  100
#define RPI_TRANSFER      104
#define RPI_CFBASE        108
#define RPI_CFNUM         112
#define RPI_CFSTATUS      116
// phase 2
#define RPI_PURBASE       0x8000
#define RPI_PURSTRIDE     0x8004
#define RPI_COEFFRBASE    0x8008
#define RPI_COEFFRSTRIDE  0x800C
#define RPI_NUMROWS       0x8010     // written last: starts phase 2
#define RPI_CONFIG2       0x8014
#define RPI_OUTYBASE      0x8018
#define RPI_OUTYSTRIDE    0x801C
#define RPI_OUTCBASE      0x8020
#define RPI_OUTCSTRIDE    0x8024
#define RPI_STATUS2       0x8028
#define RPI_FRAMESIZE     0x802C
#define RPI_MVBASE        0x8030
#define RPI_MVSTRIDE      0x8034
#define RPI_COLBASE       0x8038
#define RPI_COLSTRIDE     0x803C
#define RPI_CURRPOC       0x8040
#define RPI_REF_BASE      0x9000     // 16 x {Y addr, Y stride, C addr, C stride}

#define RPI_STATUS_COEFF_EXHAUSTED  8
#define RPI_STATUS_PU_EXHAUSTED     16

// One phase-2 register write. `value` is the final register value, except
// for address registers (RPIVID_P2_ADDR set), where it is an ARM physical
// address that the driver converts to the block's bus form ((bus) >> 6).
struct rpivid_reg {
    uint32_t offset;                 // RPI_* in 0x8000..0x803C, 0x8040, 0x9000..0x90FC
    uint32_t flags;                  // RPIVID_P2_*
    uint64_t value;
};
#define RPIVID_P2_ADDR  1u           // value is an ARM physical address
#define RPIVID_P2_LEN   2u           // value is a byte length: written as (len + 63) >> 6

// One decode job. Physical addresses must be below 1 GB (the block reaches
// RAM through the 0xC0000000 bus alias) and stay valid until the job ends.
struct rpivid_job {
    // phase 1: the command FIFO as {uint32 reg, uint32 value} pairs. Entries
    // that set RPI_BFBASE (the bitstream pointer) must be relocated: listed
    // in reloc_idx with the ARM physical address of the slice data in
    // reloc_phys; the driver writes the bus form. The FIFO may not touch the
    // registers the driver owns (PU/coeff, CFBASE/CFNUM, phase 2).
    const uint32_t *cmds;            // 2 * n_cmds words (copied by the driver)
    uint32_t        n_cmds;
    const uint32_t *reloc_idx;       // FIFO entry indices
    const uint64_t *reloc_phys;      // ARM physical addresses (< 1 GB)
    uint32_t        n_reloc;
    uint32_t        pic_height_ctbs; // PU/coeff strides are per CTB row
    // phase 2
    const struct rpivid_reg *p2;     // PU/coeff registers are filled in by the driver
    uint32_t        n_p2;
};

// Job result codes (also PIN_E_* compatible: negative = failure)
#define RPIVID_OK          0
#define RPIVID_E_NODEV   (-2)        // block absent / not powered (PIN_E_NOSYS)
#define RPIVID_E_INVAL   (-1)
#define RPIVID_E_NOMEM   (-3)
#define RPIVID_E_TIMEOUT (-10)
#define RPIVID_E_DECODE  (-7)        // phase 1 reported a bitstream error (PIN_E_IO)
#define RPIVID_E_BUSY    (-11)       // a job is still running (PIN_E_BUSY)
#define RPIVID_BUSY        1         // rpivid_poll(): not finished yet

int      rpivid_init(void);          // clock on, IRQ latch reset, version read; 0 = up
int      rpivid_up(void);
uint32_t rpivid_version(void);       // RPI_VERSION as read at init
uint32_t rpivid_clock_hz(void);
// Allocate PU/coefficient buffers for pictures up to w x h (luma samples).
int      rpivid_configure(uint32_t max_w, uint32_t max_h);
// Asynchronous: submit validates + copies the job and starts phase 1;
// poll (call it from the app's loop) starts phase 2 when phase 1 is done
// and returns RPIVID_BUSY until the picture is written, then 0 or < 0.
// timeout is per phase (0 = 100 ms).
int      rpivid_submit(const struct rpivid_job *job, uint32_t timeout_us);
int      rpivid_poll(uint32_t *p1_us, uint32_t *p2_us);
// Synchronous: submit + poll until done.
int      rpivid_decode(const struct rpivid_job *job, uint32_t timeout_us, uint32_t *p1_us, uint32_t *p2_us);
void     rpivid_shutdown(void);      // clock off; buffers freed

#endif
