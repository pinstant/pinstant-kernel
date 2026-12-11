// v3d_pool.h - buffer-object memory for the V3D: two arenas of physical RAM.
//
// Arena 0 is the .gpumem array inside the kernel image (v3d.c). Arena 1 is a
// fixed range claimed in PLATFORM_PLAN.md 1a. Both are below 1 GB (the HVS
// scans BOs out through the 0xC0000000 bus alias), Normal non-cacheable
// (mmu.c) and identity-mapped in the V3D page table (GPU VA == physical).
//
// A BO lies wholly inside one arena. Allocation tries the arenas in order;
// in each, first fit among freed ranges, then the bump pointer. Kernel BOs
// made at start-up therefore stay in arena 0. Nothing here knows about jobs:
// callers keep a BO out of the pool until no GPU job can still use it.
// Header-only so host tests run this exact code.
#pragma once
#include <stdint.h>

#define V3D_POOL_ARENAS 2
#define V3D_POOL2_BASE  0x1C000000u            // PLATFORM_PLAN.md 1a: 0x1C00_0000..0x2BFF_FFFF
#ifndef V3D_POOL2_MB
#define V3D_POOL2_MB    256u
#endif
#define V3D_POOL2_BYTES ((uint32_t)V3D_POOL2_MB << 20)
// Page-aligned allocations leave at most one hole per alternating page.
#define V3D_ARENA_MAX_FREE(bytes) ((bytes) / 4096u / 2u + 1u)

struct v3d_arena {
    uint8_t *base;                  // CPU address == GPU address of byte 0
    uint32_t bytes;
    uint32_t top;                   // bump pointer
    uint32_t used;                  // live bytes
    uint32_t nfree, max_free;       // freed ranges below top: sorted by offset, coalesced
    uint32_t *free_off, *free_len;
    uint32_t peak;                  // most live bytes so far (diagnostic)
};

static inline void v3d_arena_drop(struct v3d_arena *a, uint32_t i)
{
    for (uint32_t j = i; j + 1 < a->nfree; j++) { a->free_off[j] = a->free_off[j + 1]; a->free_len[j] = a->free_len[j + 1]; }
    a->nfree--;
}

// size is a multiple of 4096. 0 and *off, or -1 when no free range and no room above top.
static inline int v3d_arena_alloc(struct v3d_arena *a, uint32_t size, uint32_t *off)
{
    if (!size || size > a->bytes) return -1;
    for (uint32_t i = 0; i < a->nfree; i++) {
        if (a->free_len[i] < size) continue;
        *off = a->free_off[i];
        a->free_off[i] += size;
        a->free_len[i] -= size;
        if (!a->free_len[i]) v3d_arena_drop(a, i);
        a->used += size;
        if (a->used > a->peak) a->peak = a->used;
        return 0;
    }
    if (size > a->bytes - a->top) return -1;
    *off = a->top;
    a->top += size;
    a->used += size;
    if (a->used > a->peak) a->peak = a->used;
    return 0;
}

// Claim exactly [off, off + size). -1 if any of it is in use or outside.
static inline int v3d_arena_alloc_at(struct v3d_arena *a, uint32_t off, uint32_t size)
{
    if (!size || (off & 4095) || off > a->bytes || size > a->bytes - off) return -1;
    uint32_t end = off + size;
    if (off >= a->top) {                         // above the bump pointer: the gap becomes free
        if (off > a->top) {
            if (a->nfree == a->max_free) return -1;
            a->free_off[a->nfree] = a->top; a->free_len[a->nfree] = off - a->top;
            a->nfree++;
        }
        a->top = end;
    } else {                                     // must lie inside one free range
        uint32_t i = 0;
        while (i < a->nfree && !(a->free_off[i] <= off && end <= a->free_off[i] + a->free_len[i])) i++;
        if (i == a->nfree) return -1;
        uint32_t fo = a->free_off[i], fe = a->free_off[i] + a->free_len[i];
        if (fo < off && end < fe) {              // split in two
            if (a->nfree == a->max_free) return -1;
            for (uint32_t j = a->nfree; j > i + 1; j--) { a->free_off[j] = a->free_off[j - 1]; a->free_len[j] = a->free_len[j - 1]; }
            a->nfree++;
            a->free_len[i] = off - fo;
            a->free_off[i + 1] = end; a->free_len[i + 1] = fe - end;
        } else if (fo < off) {
            a->free_len[i] = off - fo;
        } else if (end < fe) {
            a->free_off[i] = end; a->free_len[i] = fe - end;
        } else {
            v3d_arena_drop(a, i);
        }
    }
    a->used += size;
    if (a->used > a->peak) a->peak = a->used;
    return 0;
}

static inline void v3d_arena_free(struct v3d_arena *a, uint32_t off, uint32_t len)
{
    a->used -= len;
    uint32_t i = 0;
    while (i < a->nfree && a->free_off[i] < off) i++;
    int merged_prev = i > 0 && a->free_off[i - 1] + a->free_len[i - 1] == off;
    int merged_next = i < a->nfree && off + len == a->free_off[i];
    if (merged_prev && merged_next) {
        a->free_len[i - 1] += len + a->free_len[i];
        v3d_arena_drop(a, i);
    } else if (merged_prev) {
        a->free_len[i - 1] += len;
    } else if (merged_next) {
        a->free_off[i] = off;
        a->free_len[i] += len;
    } else {
        if (a->nfree == a->max_free) return;    // table full: leak this range
        for (uint32_t j = a->nfree; j > i; j--) { a->free_off[j] = a->free_off[j - 1]; a->free_len[j] = a->free_len[j - 1]; }
        a->free_off[i] = off; a->free_len[i] = len;
        a->nfree++;
    }
    // the last free range touching the bump pointer goes back to it
    if (a->nfree && a->free_off[a->nfree - 1] + a->free_len[a->nfree - 1] == a->top) {
        a->top = a->free_off[a->nfree - 1];
        a->nfree--;
    }
}

// The arena that wholly contains [address, address + size), or 0. A range
// that crosses an arena's end, or lies between arenas, belongs to none.
static inline struct v3d_arena *v3d_pool_find(struct v3d_arena *arenas, unsigned count, uintptr_t address, uint32_t size)
{
    for (unsigned i = 0; i < count; i++) {
        uintptr_t base = (uintptr_t)arenas[i].base;
        if (address >= base && address - base <= arenas[i].bytes && size <= arenas[i].bytes - (address - base))
            return &arenas[i];
    }
    return 0;
}

// Allocate size bytes (rounded up to pages) from the first arena that can
// hold them. 0 and *map, or -1: no single arena has that much in one piece.
static inline int v3d_pool_alloc(struct v3d_arena *arenas, unsigned count, uint32_t size, uint8_t **map, uint32_t *rounded)
{
    if (!size || size > 0xFFFFF000u) return -1;
    size = (size + 4095) & ~4095u;
    for (unsigned i = 0; i < count; i++) {
        uint32_t off;
        if (v3d_arena_alloc(&arenas[i], size, &off)) continue;
        *map = arenas[i].base + off;
        *rounded = size;
        return 0;
    }
    return -1;
}

static inline int v3d_pool_alloc_at(struct v3d_arena *arenas, unsigned count, uintptr_t address, uint32_t size, uint32_t *rounded)
{
    if (!size || size > 0xFFFFF000u) return -1;
    size = (size + 4095) & ~4095u;
    struct v3d_arena *a = v3d_pool_find(arenas, count, address, size);
    if (!a || v3d_arena_alloc_at(a, (uint32_t)(address - (uintptr_t)a->base), size)) return -1;
    *rounded = size;
    return 0;
}

// 0, or -1 when [address, address + len) is in no arena (nothing changes).
static inline int v3d_pool_free(struct v3d_arena *arenas, unsigned count, uintptr_t address, uint32_t len)
{
    struct v3d_arena *a = v3d_pool_find(arenas, count, address, len);
    if (!a || !len) return -1;
    v3d_arena_free(a, (uint32_t)(address - (uintptr_t)a->base), len);
    return 0;
}

static inline uint32_t v3d_pool_total(const struct v3d_arena *arenas, unsigned count, int used)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < count; i++) n += used ? arenas[i].used : arenas[i].bytes;
    return n;
}
