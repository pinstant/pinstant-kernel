// v3d_pack_helpers.h - what the generated v3d42_pack.h needs from its
// environment: the bit-packing helpers (after Mesa's util/bitpack_helpers.h
// and src/broadcom/cle/v3d_packet_helpers.h, MIT, Copyright (C) 2016 Intel
// Corporation / Broadcom), without libc, plus our control-list types.
//
// Addresses in packets are plain 32-bit V3D virtual addresses (v3d.c maps
// GPU VA == ARM physical address for its memory pool), so there is nothing
// to relocate: __gen_emit_reloc is a no-op.

#ifndef V3D_PACK_HELPERS_H
#define V3D_PACK_HELPERS_H

#include <stdint.h>
#include <stdbool.h>

void *memcpy(void *d, const void *s, unsigned long n);    // io.c
#ifndef assert
#define assert(x) ((void)0)
#endif

struct v3d_cl;                               // v3d_cl.h
typedef struct v3d_cl __gen_user_data;
typedef uint32_t __gen_address_type;

static inline uint32_t __gen_address_offset(const __gen_address_type *a) { return *a; }
static inline void __gen_emit_reloc(__gen_user_data *d, const __gen_address_type *a)
{
    (void)d; (void)a;
}

static inline uint64_t util_bitpack_uint(uint64_t v, uint32_t start, uint32_t end)
{
    (void)end;
    return v << start;
}

static inline uint64_t util_bitpack_sint(int64_t v, uint32_t start, uint32_t end)
{
    const int bits = (int)(end - start + 1);
    const uint64_t mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    return ((uint64_t)v & mask) << start;
}

static inline int64_t v3d_lroundf(float f)
{
    return (int64_t)(f < 0 ? f - 0.5f : f + 0.5f);
}

static inline uint64_t util_bitpack_sfixed(float v, uint32_t start, uint32_t end,
                                           uint32_t fract_bits)
{
    const int64_t iv = v3d_lroundf(v * (float)(1 << fract_bits));
    const uint64_t mask = ~0ull >> (64 - (end - start + 1));
    return ((uint64_t)iv & mask) << start;
}

static inline uint64_t util_bitpack_ufixed(float v, uint32_t start, uint32_t end,
                                           uint32_t fract_bits)
{
    (void)end;
    return (uint64_t)v3d_lroundf(v * (float)(1 << fract_bits)) << start;
}

static inline uint32_t fui(float f)
{
    union { float f; uint32_t u; } x;
    x.f = f;
    return x.u;
}

#endif
