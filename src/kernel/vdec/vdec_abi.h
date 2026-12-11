// vdec_abi.h - the HEVC decoder for programs (ABI rc9 116..119), on top of
// rpivid.c. abi.c owns the table and the BO handles; it passes the calling
// program and a lookup from handle to physical address + size.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef VDEC_ABI_H
#define VDEC_ABI_H

#include <stdint.h>

#ifndef USE_VDEC
#define USE_VDEC 0
#endif

struct pin_vdec_job;
// 0 and *phys / *size for a BO of prog, else nonzero.
typedef int (*vdec_bo_lookup)(void *prog, uint32_t handle, uint64_t *phys, uint64_t *size);

int  vdec_abi_open(void *prog, uint32_t codec, uint32_t max_w, uint32_t max_h);
int  vdec_abi_close(void *prog);
int  vdec_abi_submit(void *prog, const struct pin_vdec_job *job, vdec_bo_lookup lookup);
int  vdec_abi_poll(void *prog, uint32_t *p1_us, uint32_t *p2_us);
// Teardown of prog (exit / kill): closes the decoder if it holds it.
void vdec_abi_release(void *prog);
// Before abi.c frees a BO: lets a running job that uses it finish first.
void vdec_abi_bo_freeing(void *prog, uint32_t handle);

#endif
