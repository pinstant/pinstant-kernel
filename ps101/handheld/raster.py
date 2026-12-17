"""Specialize the generated copy of Pinstant pgl for the PS101 CPU."""
from pathlib import Path
import sys
src,dst=map(Path,sys.argv[1:])
s=src.read_text()
def replace(old,new):
    global s
    if s.count(old)!=1: raise ValueError('Unexpected pgl source at '+old[:45])
    s=s.replace(old,new)
# Nearest sampling for the small panel. Avoid wrapping divides for the
# common power-of-two textures. Keep general blending for effects.
s=s[:s.index('static void sample(')]+r"""
static inline int texcoord(float x,int w,int repeat) {
    int v=(int)x;
    v-=x<v;
    if(!repeat)return v<0?0:v>=w?w-1:v;
    if(!(w&(w-1)))return v&(w-1);
    int r=v%w;
    return r<0?r+w:r;
}
static inline uint32_t nearest(const struct pgl_tex *t,float u,float v) {
    int w=t->w[0],h=t->h[0];
    int x=texcoord(u*w,w,t->wrap_s==GL_REPEAT);
    int y=texcoord(v*h,h,t->wrap_t==GL_REPEAT);
    return t->data[0][y*w+x];
}
static inline void sample(const struct pgl_tex *t, float s, float tt, float out[4]) {
    unsigned p=nearest(t,s,tt);
    for(int k=0;k<4;k++) out[k]=((p>>(k*8))&255)*(1.f/255.f);
}
""" + s[s.index('static float factor('):]
replace('    for (int y = y0; y < y1; y++)',r"""
    int direct=st->variant!=PGL_V_COLOR && st->tex && st->color_mask==15;
    int light=st->blend && st->blend_src==GL_ZERO && st->blend_dst==GL_ONE_MINUS_SRC_COLOR;
    direct=direct && (!st->blend || light);
    for(int j=0;j<3;j++) direct=direct && tri[j].r==1 && tri[j].g==1 && tri[j].b==1 && tri[j].a==1;
    float inv_area=1.0f/A;
    for (int y = y0; y < y1; y++)""")
s=s.replace(') / A;',') * inv_area;')
replace('            float col[4];',r"""
            if(direct) {
                float u=(w0*v[0].s+w1*v[1].s+w2*v[2].s)*rw;
                float t=(w0*v[0].t+w1*v[1].t+w2*v[2].t)*rw;
                unsigned pixel=nearest(st->tex,u,t);
                if(st->variant==PGL_V_TEX_ATEST && (pixel>>24)<170)continue;
                if(light) {
                    unsigned dest=soft_color[idx],lit=0;
                    for(int c=0;c<32;c+=8) {
                        unsigned a=(dest>>c)&255,b=(pixel>>c)&255;
                        lit|=((a*(255-b)+127)/255)<<c;
                    }
                    pixel=lit;
                }
                soft_color[idx]=pixel;
                if(st->depth_write)depth[idx]=z;
                continue;
            }
            float col[4];""")
# Keep PGL's clip and cull decisions identical on the CPU and GPU.
replace('static int W, H;', '''#include "services.h"
static int gpu_frame;
static int W, H;''')
replace('vused = 0; }','vused = 0; gpu_frame=mali && W==320 && H==240 && mali->begin(); }')
replace('    for (int i = 0; i < W * H; i++)','''    if(gpu_frame){mali->clear(mask,cc,d);return;}
    for (int i = 0; i < W * H; i++)''')
replace('{ (void)t; }','{ if(mali)mali->invalidate(t); }')
replace('{ (void)t; (void)level;', '{ if(mali && !level)mali->invalidate(t); (void)level;')
replace('if (pgl_soft_present) pgl_soft_present(soft_color, W, H);','''const uint32_t *p=gpu_frame?mali->submit():soft_color;
    if(!p)mali=0;
    if(p && pgl_soft_present)pgl_soft_present(p,W,H);''')
replace('    if (st->cull == 3) return;', '''    if (st->cull == 3) return;
    if(gpu_frame) {
        float pos[12];
        for(int i=0;i<3;i++){
            pos[i*4]=v[i].x;pos[i*4+1]=v[i].y;
            pos[i*4+2]=v[i].z;pos[i*4+3]=v[i].iw;
        }
        mali->tri(st,tri,pos);return;
    }''')
if not dst.exists() or dst.read_text()!=s:dst.write_text(s)
