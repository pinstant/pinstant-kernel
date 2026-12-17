/* Pinstant dynamic resolution report, optional PDR1 side table. SPDX-License-Identifier: MIT
 *
 * A game that renders at a dynamic resolution (pin_dynres.h) tells the OS its
 * current scale, and the performance overlay shows it. An OS without this
 * table returns NULL from get_abi(PIN_DYNRES_ABI, ...): skip the report.
 * Same file as the SDK's include/pinstant/pin_dynres_abi.h. */
#ifndef PIN_DYNRES_ABI_H
#define PIN_DYNRES_ABI_H
#include <stdint.h>
#define PIN_DYNRES_ABI 0x31524450u /* PDR1 */
struct pin_dynres_api {
    uint32_t abi_major,abi_minor,size,reserved;
    /* scale_x10: tenths of a percent of the full width (1000 = full size);
     * 0 = dynamic resolution is off (the overlay shows nothing). w x h is the
     * size rendered now. The game or screensaver on screen only; others get
     * PIN_E_ACCES. The overlay forgets a report after 3 s without a new one,
     * and when the program ends. */
    int (*report)(uint32_t scale_x10,uint32_t w,uint32_t h);
    /* abi_minor >= 1 (check size): the same with the lowest scale in use,
     * min_x10 (0 = not told), for the overlay's "Dynamic ... min 35%". */
    int (*report2)(uint32_t scale_x10,uint32_t w,uint32_t h,uint32_t min_x10);
    /* abi_minor >= 2 (check size): the same with the GPU's share of the frame budget,
     * gpu_x10 (tenths of a percent, 0 = not told), and flags: PIN_DYNRES_F_CPU_BOUND =
     * frames miss their budget while the GPU is mostly idle (the size is left alone). */
    int (*report3)(uint32_t scale_x10,uint32_t w,uint32_t h,uint32_t min_x10,uint32_t gpu_x10,uint32_t flags);
    /* abi_minor >= 2: the GPU's busy time so far, microseconds (binning, rendering, compute
     * and cache cleans, as the OS's job scheduler sees them: kick to done interrupt). Only
     * grows; the difference across one frame is that frame's GPU time when the caller is the
     * only program using the GPU (the one on screen). 0 = no GPU, else PIN_E_ACCES. */
    int (*gpu_us)(uint64_t *us);
};
#define PIN_DYNRES_F_CPU_BOUND 1u
#endif
