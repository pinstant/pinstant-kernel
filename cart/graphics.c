/* SPDX-License-Identifier: GPL-2.0-or-later
 * Separate PGL context for games. Dashboard textures and viewport stay live. */
#include "graphics.h"
#include <stdio.h>
#define pglb_init cp_init
#define pglb_begin_frame cp_begin
#define pglb_alloc cp_alloc
#define pglb_draw cp_draw
#define pglb_clear cp_clear
#define pglb_tex_update cp_update
#define pglb_tex_delete cp_delete
#define pglb_end_frame cp_end
#define pglb_finish cp_finish
#define pglb_shutdown cp_shutdown
#define pgl_soft_present cp_present
#define pgl_present_override cp_override
#define soft_color cp_color
#ifdef __arm__
/* Same specialized PGL rasterizer as the GLQuake provider. */
#include "pgl_soft.c"
const struct mali_ops *mali;
extern const struct mali_ops *mali_start(void);
extern void mali_stop(void);
#else
#include <math.h>
static float round_down(float a){int i=(int)a;return i-(a<i);}
#define floorf(x) round_down(x)
#define ceilf(x) (-round_down(-(x)))
#include "../src/pgl/pgl_soft.c"
#endif
enum { SLOTS=16, SIDE=128 };
static struct pgl_tex textures[SLOTS];
static uint32_t texels[SLOTS][SIDE*SIDE],colors[320*240],*target;
static float depths[320*240];
static unsigned opened,active,vertices,completed,faults;
static int accelerated;
void graphics_open(uint32_t *dst){
    target=dst;
    W=320;H=240;soft_color=colors;depth=depths;
    memset(textures,0,sizeof textures);
    opened=active=completed=faults=accelerated=0;
}
void graphics_close(void){
#ifdef __arm__
    if(mali)mali_stop();
    mali=0;
#endif
    active=0;target=0;
}
const char *graphics_status(void){
    static char result[32];
    if(!opened)return "surface";
    snprintf(result,sizeof result,"%s %u err %u",accelerated?"Mali-450":"PGL CPU",completed,faults);
    return result;
}
int CART_CALL graphics_begin(uint32_t c){
    if(!target||active)return 0;
#ifdef __arm__
    if(!opened)mali=mali_start();
#endif
    opened=active=1;vertices=0;
    cp_begin();
    float rgba[4];
    for(int i=0;i<4;i++)rgba[i]=((c>>(24-8*i))&255)/255.f;
    cp_clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT,rgba,1);
    return 1;
}
int CART_CALL graphics_texture(unsigned id,unsigned w,unsigned h,const uint32_t *pixels){
    if(!target||active||!id||id>=SLOTS||!pixels||!w||!h||w>SIDE||h>SIDE)return 0;
    struct pgl_tex *t=textures+id;
    t->id=id;t->w[0]=w;t->h[0]=h;t->levels=1;
    t->data[0]=texels[id];t->wrap_s=t->wrap_t=GL_CLAMP_TO_EDGE;
    t->mag_filter=t->min_filter=GL_NEAREST;
    memcpy(texels[id],pixels,w*h*4);
    cp_update(t,0,0,0,w,h);
    return 1;
}
int CART_CALL graphics_draw(const struct cart_vertex *v,unsigned n,unsigned id,unsigned flags){
    if(!active||!v||!n||n%3||n>15000-vertices||id>=SLOTS||
       (id&&!textures[id].levels)||(flags&~7u))return 0;
    struct pgl_state st={.tex=id?textures+id:0,.variant=id?PGL_V_TEX:PGL_V_COLOR,
        .blend=!!(flags&CART_BLEND),.blend_src=GL_SRC_ALPHA,.blend_dst=GL_ONE_MINUS_SRC_ALPHA,
        .depth_test=!!(flags&CART_DEPTH),.depth_write=!!(flags&CART_DEPTH),
        .depth_func=GL_LESS,.depth_f=1,.color_mask=15,.vp_w=320,.vp_h=240,
        .cull=flags&CART_CULL_BACK?2:0};
    _Static_assert(sizeof(struct cart_vertex)==sizeof(struct pgl_vtx),"PGL vertex layout");
    vertices+=n;
    cp_draw(&st,(struct pgl_vtx *)(uintptr_t)v,n);
    return 1;
}
int CART_CALL graphics_finish(void){
    if(!active)return 0;
    active=0;
    const unsigned *src=colors;
    accelerated=0;
#ifdef __arm__
    if(gpu_frame){
        src=mali->submit();
        if(!src){mali=0;faults++;return 0;}
        accelerated=1;
    }
#endif
    for(unsigned i=0;i<320*240;i++){
        unsigned c=src[i];
        target[i]=((c&255)<<16)|(c&0xff00)|((c>>16)&255);
    }
    completed++;
    return 1;
}
