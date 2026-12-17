/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
static unsigned group,lane,pixels[76801];
#define __kernel
#define __global
#define __builtin_amdgcn_workgroup_id_x() group
#define __builtin_amdgcn_workitem_id_x() lane
#include "triangle.cl"
int main(void){
    pixels[76800]=0xcafe;
    for(group=0;group<=1200;group++)
        for(lane=0;lane<64;lane++)triangle(pixels);
    return pixels[76800]!=0xcafe||fwrite(pixels,4,76800,stdout)!=76800;
}
