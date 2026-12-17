/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <pinstant/pin.h>
#include <GL/gl.h>
#include "pgl_backend.h"
#include "graphics.h"
#include <stdio.h>
#include <string.h>
extern void cart_fault(void);
static struct pgl_tex tex[16];
static unsigned *surface,passes,vertices;
static int ready,active,resolved;
static void resolve(const void *buf,int w,int h,int pitch){
    if(w!=320||h!=240||pitch<1280)return;
    /* V3D scanout uses XRGB words, with R/B swap done by the store. */
    for(int y=0;y<h;y++)memcpy(surface+y*w,(const char*)buf+y*pitch,w*4);
    resolved=1;
}
static int init(void){
    if(!ready){
        if(pglb_init(320,240)){pin_log("PCART V3D unavailable\n");cart_fault();return 0;}
        pgl_present_override=resolve;
        ready=1;
    }
    return 1;
}
void graphics_open(uint32_t *p){surface=p;passes=0;}
void graphics_close(void){
    if(!ready)return;
    for(int i=1;i<16;i++)if(tex[i].be)pglb_tex_delete(tex+i);
    pgl_present_override=NULL;pglb_shutdown();ready=active=0;
}
const char *graphics_status(void){
    static char msg[32];
    snprintf(msg,sizeof msg,ready?"V3D 4.2 passes %u":"surface %u",passes);
    return msg;
}
int CART_CALL graphics_texture(unsigned id,unsigned w,unsigned h,const uint32_t *data){
    if(active||!id||id>=16||!data||!w||w>128||!h||h>128||!init())return 0;
    struct pgl_tex *t=tex+id;
    t->id=id;t->w[0]=w;t->h[0]=h;t->levels=1;
    t->wrap_s=t->wrap_t=GL_CLAMP_TO_EDGE;t->mag_filter=t->min_filter=GL_NEAREST;
    t->data[0]=(uint32_t*)data;
    pglb_tex_update(t,0,0,0,w,h);
    t->data[0]=NULL;
    return t->be!=NULL;
}
int CART_CALL graphics_begin(uint32_t c){
    if(active||!init())return 0;
    active=1;vertices=0;
    pglb_begin_frame();
    float color[4];
    for(int i=0;i<4;i++)color[i]=((c>>(24-i*8))&255)/255.f;
    pglb_clear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT,color,1.f);
    return 1;
}
int CART_CALL graphics_draw(const struct cart_vertex *v,unsigned n,unsigned id,unsigned flags){
    if(!active||!v||!n||n%3||n>15000-vertices||id>=16||(id&&!tex[id].be)||(flags&~7u))return 0;
    struct pgl_vtx *dst=pglb_alloc(n);
    if(!dst)return 0;
    vertices+=n;
    _Static_assert(sizeof *dst==sizeof *v,"PGL vertex size");
    memcpy(dst,v,n*sizeof *dst);
    /* Match the SDK GL front end's Vulkan clip space conversion. */
    for(unsigned j=0;j<n;j++){dst[j].y=-v[j].y;dst[j].z=.5f*(v[j].z+v[j].w);}
    struct pgl_state st={.tex=id?tex+id:NULL,.variant=id?PGL_V_TEX:PGL_V_COLOR,
        .blend=!!(flags&CART_BLEND),.blend_src=GL_SRC_ALPHA,.blend_dst=GL_ONE_MINUS_SRC_ALPHA,
        .depth_test=!!(flags&CART_DEPTH),.depth_write=!!(flags&CART_DEPTH),
        .depth_func=GL_LESS,.depth_f=1,.color_mask=15,.vp_w=320,.vp_h=240,
        .cull=flags&CART_CULL_BACK?2:0};
    pglb_draw(&st,dst,n);
    return 1;
}
int CART_CALL graphics_finish(void){
    if(!active)return 0;
    active=resolved=0;
    pglb_end_frame();
    if(!resolved){pin_log("PCART V3D submit failed\n");cart_fault();return 0;}
    passes++;
    return 1;
}
