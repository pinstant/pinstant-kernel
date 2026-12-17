/* SPDX-License-Identifier: GPL-2.0-or-later
 * Direct XRGB scanout for PC64 carts. GOP still owns the display mode.
 * Never assume that the CPU-visible pitch equals the horizontal resolution. */
#pragma once
struct pc_scanout {
    uintptr_t base;
    unsigned stride;
};
static int scanout_setup(struct pc_scanout *s,uintptr_t base,uint64_t bytes,
                         unsigned stride,unsigned width,unsigned height,
                         unsigned x,unsigned y,unsigned w,unsigned h){
    if(!base||!w||!h||stride<width||stride>65536||height>65536||
       w>width||h>height||x>width-w||y>height-h||
       bytes<(uint64_t)stride*height*4||base>UINTPTR_MAX-bytes||
       (stride&3)||(w&3)||((base+4ull*x)&15))return 0;
    s->base=base+4ull*((uint64_t)stride*y+x);
    s->stride=stride;
    return 1;
}
struct pc_damage {
    unsigned previous[240][320];
    unsigned first[240],end[240];
    int valid;
};
/* Compare cacheable source pixels. Never read from the display aperture. */
static unsigned scanout_damage(struct pc_damage *d,const unsigned *src,unsigned w){
    unsigned area=0;
    for(unsigned y=0;y<240;y++,src+=320){
        unsigned *old=d->previous[y],l=0,r=320;
        if(d->valid){
            while(l<320&&src[l]==old[l])l++;
            while(r>l&&src[r-1]==old[r-1])r--;
        }
        if(l==r){d->first[y]=d->end[y]=0;continue;}
        for(unsigned i=l;i<r;i++)old[i]=src[i];
        d->first[y]=((l*w+319)/320)&~3u;
        d->end[y]=(((r*w+319)/320)+3)&~3u;
        area+=d->end[y]-d->first[y];
    }
    d->valid=1;
    return area;
}
static void scanout_cart(const struct pc_scanout *s,unsigned w,unsigned h,
                         const unsigned *src,const unsigned *map,unsigned *row,
                         const struct pc_damage *damage){
    typedef unsigned quad __attribute__((vector_size(16),aligned(1)));
    unsigned last=240;
    for(unsigned y=0;y<h;y++){
        unsigned sy=y*240/h;
        unsigned l=damage->first[sy],r=damage->end[sy];
        if(l==r)continue;
        if(sy!=last){
            const unsigned *line=src+sy*320;
            for(unsigned x=l;x<r;x++)row[x]=line[map[x]];
            last=sy;
        }
        unsigned *dst=(unsigned *)(s->base+4ull*y*s->stride);
        for(unsigned x=l;x<r;x+=4){
            quad v;
            __builtin_memcpy(&v,row+x,16);
            __asm__ volatile("movntdq %1,%0":"=m"(*(quad *)(dst+x)):"x"(v));
        }
    }
    __asm__ volatile("sfence":::"memory");
}
