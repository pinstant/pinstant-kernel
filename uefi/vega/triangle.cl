/* SPDX-License-Identifier: GPL-2.0-or-later
 * First compute dispatch test. 1200 groups of 64 work items, one per
 * XRGB pixel. No display or MMIO access. Destination is a scratch buffer.
 * At y=24 the first two covered pixels are 159 and 160. Each successive
 * row expands by one pixel per side, ending at y=215 with clipped edges. */
#ifdef __OPENCL_C_VERSION__
__attribute__((reqd_work_group_size(64,1,1)))
#endif
__kernel void triangle(__global unsigned *out){
    unsigned i=__builtin_amdgcn_workgroup_id_x()*64+__builtin_amdgcn_workitem_id_x();
    if(i>=320*240)return;
    unsigned x=i%320,y=i/320;
    unsigned distance=x<160?159-x:x-160;
    out[i]=y<216 && y>=24+distance ? (0x400000u | (y<<8) | (x&255)) : 0x10142au;
}
