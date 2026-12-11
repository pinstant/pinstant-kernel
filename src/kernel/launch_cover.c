// GPL-2.0-or-later
#include <stddef.h>
#include "launch_cover.h"
#include "games.h"
#include "hvs.h"
#include "storage_int.h"
#include "sysui_draw.h"
#include "liveview.h"
#include <stdlib.h>
#include <string.h>
#define W 1280
#define H 720
static struct prog *owner;
// HVS BUS aliases only physical RAM below 1 GiB. malloc uses the high
// OS heap (0x40000000+), which CPU screenshots can read but HVS cannot.
// NOLOAD framebuffer storage stays below the linker's 288 MiB kernel limit.
static uint32_t scanout[W*H] __attribute__((aligned(64),section(".fbmem")));
static uint32_t *pixels;
void dcache_clean_range(const void *,unsigned long);
static uint32_t mix(uint32_t a,uint32_t b,unsigned t) {
    uint32_t out=0;for(unsigned shift=0;shift<32;shift+=8)
        out|=(((((a>>shift)&255)*(65536-t)+((b>>shift)&255)*t)>>16)&255)<<shift;
    return out;
}
static uint32_t sample(game_image_t image,uint64_t x,uint64_t y) {
    unsigned ix=(unsigned)(x>>16),iy=(unsigned)(y>>16),nx=ix+1<(unsigned)image.w?ix+1:ix,ny=iy+1<(unsigned)image.h?iy+1:iy;
    return mix(mix(image.pixels[iy*image.w+ix],image.pixels[iy*image.w+nx],(unsigned)x&65535),
        mix(image.pixels[ny*image.w+ix],image.pixels[ny*image.w+nx],(unsigned)x&65535),(unsigned)y&65535);
}
static void background(game_image_t image) {
    uint64_t crop_w=image.w,crop_h=image.h;
    if(crop_w*H>crop_h*W)crop_w=crop_h*W/H;else crop_h=crop_w*H/W;
    if(!crop_w)crop_w=1;
    if(!crop_h)crop_h=1;
    uint64_t ox=((uint64_t)image.w-crop_w)*32768,oy=((uint64_t)image.h-crop_h)*32768;
    for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++) {
        uint32_t p=sample(image,ox+((crop_w-1)*x*65536)/(W-1),oy+((crop_h-1)*y*65536)/(H-1));
        unsigned shade=145+95*x/W;
        unsigned r=((p>>16)&255)*shade/255,g=((p>>8)&255)*shade/255,b=(p&255)*shade/255;
        pixels[y*W+x]=0xff000000|(r<<16)|(g<<8)|b;
    }
}
static void wordmark(game_image_t image) {
    uint32_t *source=(uint32_t *)image.pixels; // caller-owned decode; filter in premultiplied alpha
    for(int i=0;i<image.w*image.h;i++) {
        unsigned a=source[i]>>24;uint32_t color=a<<24;
        for(unsigned shift=0;shift<24;shift+=8)color|=(((source[i]>>shift)&255)*a/255)<<shift;
        source[i]=color;
    }
    unsigned w=450,h=(unsigned)((uint64_t)image.h*w/image.w);
    if(h>150){h=150;w=(unsigned)((uint64_t)image.w*h/image.h);}
    if(!w||!h)return;
    for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++) {
        uint32_t p=sample(image,(uint64_t)x*(image.w-1)*65536/(w>1?w-1:1),(uint64_t)y*(image.h-1)*65536/(h>1?h-1:1));
        uint32_t *d=&pixels[(y+48)*W+x+48];unsigned a=p>>24;uint32_t out=0xff000000;
        for(unsigned sh=0;sh<24;sh+=8)out|=((((p>>sh)&255)+((*d>>sh)&255)*(255-a)/255)&255)<<sh;
        *d=out;
    }
}
int launch_cover_showing(void) { return pixels!=NULL; }
void launch_cover_abort(struct prog *p) {
    if(owner!=p || !pixels)return;
    hvs_release_app(); // latch a kernel framebuffer copy before releasing artwork
    pixels=NULL;owner=NULL;
}
void launch_cover_begin(struct prog *p,const char *id) {
    if(owner==p && pixels)return;
    if(pixels)launch_cover_abort(owner);
    pixels=scanout;owner=p;
    for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++)pixels[y*W+x]=0xff10151f;
    dcache_clean_range(pixels,W*H*4);hvs_present_scaled(pixels,W,H,W*4);
    game_image_t art=games_load_launch_art(id,GAME_ART_HERO);
    if(!art.pixels)art=games_load_launch_art(id,GAME_ART_CARD);
    if(art.pixels && art.w>0 && art.h>0)background(art);
    free((void *)art.pixels);
    game_image_t logo=games_load_launch_art(id,GAME_ART_LOGO);
    if(logo.pixels && logo.w>0 && logo.h>0)wordmark(logo);
    else {
        game_info_t info;int i=games_find(id);memset(&info,0,sizeof(info));
        if(i>=0)games_internal(i,&info,NULL,NULL,NULL);
        sysui_fonts_init();struct surf s={pixels,W,H,W};
        su_text(&s,&sysui_f_title,48,48,info.title[0]?info.title:id,0xffffff,W-48);
    }
    free((void *)logo.pixels);
    dcache_clean_range(pixels,W*H*4);hvs_present_scaled(pixels,W,H,W*4);
    st_log("launch cover: %s retained until first frame",id);
}
void launch_cover_resume(struct prog *p,const char *id) {
    if(owner==p && pixels)return;
    const void *last;unsigned w,h;
    if(!liveview_cover(id,&last,&w,&h)){launch_cover_begin(p,id);return;}
    if(pixels)launch_cover_abort(owner);
    // Kernel-owned low memory like scanout: the same hand-over rules apply.
    pixels=(uint32_t *)last;owner=p;
    hvs_present_scaled(last,w,h,w*4);
    st_log("launch cover: %s shows its last frame until the first new one",id);
}
int launch_cover_pending(const struct prog *p) {return owner==p && pixels;}
void launch_cover_presented(struct prog *p,uint64_t before) {
    if(owner!=p || !pixels)return;
    uint64_t after=hvs_last_latch_us();
    if(after<=before)return; // keep backing alive after a failed latch
    pixels=NULL;owner=NULL;
    st_log("launch cover: first frame latched");
}
