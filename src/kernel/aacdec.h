// aacdec.h - AAC decoding for programs (ABI rc10 entries 123..126), on top
// of faad2 2.11.4 (src/faad2, GPL-2.0-or-later). The calls run in the
// calling program's time: one packet per call, bounded sizes, every input
// copied into kernel buffers first. Agent E.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AACDEC_H
#define AACDEC_H

#include <stdint.h>

#ifndef USE_AAC
#define USE_AAC 0
#endif

struct pin_aac_info;
struct pin_aac_frame;

// `prog` is the owner (struct prog *); handles are only valid for it.
int     aac_abi_open(void *prog, const void *asc, uint32_t asc_len, uint32_t flags,
                     struct pin_aac_info *info);
int64_t aac_abi_decode(void *prog, int h, const void *pkt, uint32_t len,
                       void *pcm, uint32_t pcm_cap, struct pin_aac_frame *out);
int     aac_abi_reset(void *prog, int h);
int     aac_abi_close(void *prog, int h);
// Teardown of prog (exit / kill): closes every decoder it left open.
void    aac_abi_release(void *prog);

#endif
