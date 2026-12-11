// v3d_cl.h - building V3D control lists with the generated packers.
//
// cl_emit() mirrors Mesa's src/broadcom/cl/v3d_cl.h / gallium v3d_cl.h macro
// (MIT, Copyright (C) 2017 Broadcom): declare the packet struct with its
// header (opcode, sub id) filled in, let the body set fields, then pack it
// at the list's write pointer and advance.
//
//   cl_emit(&cl, TILE_COORDINATES, c) { c.tile_column_number = 1; }

#ifndef V3D_CL_H
#define V3D_CL_H

#include "v3d42_pack.h"

struct v3d_cl {
    uint8_t  *base;          // CPU pointer (non-cacheable GPU pool)
    uint32_t  va;            // V3D virtual address of base
    uint8_t  *next;          // write pointer
    uint32_t  size;          // bytes available
    int       overflow;      // set if a packet did not fit (list is bad)
};

static inline void cl_init(struct v3d_cl *cl, void *cpu, uint32_t va, uint32_t size)
{
    cl->base = cl->next = (uint8_t *)cpu;
    cl->va = va;
    cl->size = size;
    cl->overflow = 0;
}
static inline uint32_t cl_offset(const struct v3d_cl *cl) { return (uint32_t)(cl->next - cl->base); }
static inline uint32_t cl_addr(const struct v3d_cl *cl)   { return cl->va + cl_offset(cl); }

// Where the next packet would go: a 32-byte scratch area when out of room,
// so a too-small list fails visibly (overflow flag) instead of scribbling.
static inline uint8_t *cl_reserve(struct v3d_cl *cl, uint32_t len)
{
    static uint8_t scratch[64];
    if (cl_offset(cl) + len > cl->size) { cl->overflow = 1; return scratch; }
    return cl->next;
}
static inline void cl_advance(struct v3d_cl *cl, uint32_t len)
{
    if (!cl->overflow) cl->next += len;
}

#define V3DX(x)               V3D42_##x
#define cl_packet_header(p)   V3DX(p##_header)
#define cl_packet_length(p)   V3DX(p##_length)
#define cl_packet_pack(p)     V3DX(p##_pack)
#define cl_packet_struct(p)   V3DX(p)

#define cl_emit(cl, packet, name)                                              \
    for (struct cl_packet_struct(packet) name = { cl_packet_header(packet) },  \
         *_loop_once = &name;                                                  \
         _loop_once != 0;                                                      \
         ({ cl_packet_pack(packet)((cl), cl_reserve((cl), cl_packet_length(packet)), &name); \
            cl_advance((cl), cl_packet_length(packet));                        \
            _loop_once = 0; }))

#endif
