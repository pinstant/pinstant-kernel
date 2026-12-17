// Dashboard PGL backend. Orthographic, convex GL_QUADS only.
#include "pocket.h"
#include <GL/gl.h>
#include "pgl_backend.h"
typedef struct pgl_vtx V;
static V verts[96000];
static int next;
#ifdef PIN_PROFILE_UEFI
#define RASTER_W 1920
#define RASTER_H 1080
extern void pc_present(const unsigned *,unsigned,unsigned);
#else
#define RASTER_W 640
#define RASTER_H 480
#endif
static unsigned canvas[RASTER_H][RASTER_W];
int pglb_init(int w,int h){return w!=RASTER_W||h!=RASTER_H;}
void pglb_begin_frame(void){next=0;}
V *pglb_alloc(int n){
    if(n<0||n>96000-next){REPORT[56]++;return NULL;}
    V *p=verts+next;next+=n;return p;
}
void pglb_tex_update(struct pgl_tex*t,int l,int x,int y,int w,int h){}
void pglb_tex_delete(struct pgl_tex*t){}
void pglb_shutdown(void){}
void pglb_finish(void){}
void pglb_end_frame(void){
#ifdef PIN_PROFILE_UEFI
    pc_present(canvas[0],RASTER_W,RASTER_H);REPORT[55]++;
#else
    unsigned *dst=(unsigned*)fb;
    for(int y=0;y<480;y++)for(int x=0;x<640;x++)*dst++=canvas[y][x];
    flip();REPORT[55]++;
#endif
}
#ifndef PIN_PROFILE_UEFI
void invite(void){
    unsigned h=0;
    for(int y=0;y<480;y+=2)for(int x=0;x<640;x+=2)h=h*31+canvas[y][x];
    REPORT[58]=h;
    for(int y=0;y<480;y++)for(int x=0;x<640;x++)((unsigned*)fb)[y*640+x]=canvas[y][x];
    fillRect(0,401,640,79,BG);fillRect(0,401,640,2,PINK);
    label(320,407,"A   Dashboard      X   Starline      Y   Snake",INK,1);
#ifndef STANDALONE
    label(320,445,"Start   Controls      /      B   goodluckOS in 6 seconds",PINK,0);
#endif
    flip();
}
#endif
static int clamp(int x,int hi){return x<0?0:x>hi?hi:x;}
static unsigned pack(float r,float g,float b,float a){
    return (unsigned)(a*255+.5f)<<24|(unsigned)(r*255+.5f)<<16|(unsigned)(g*255+.5f)<<8|(unsigned)(b*255+.5f);
}
void pglb_clear(unsigned mask,const float c[4],float d){
    if(!(mask&GL_COLOR_BUFFER_BIT))return;
    unsigned col=pack(c[0],c[1],c[2],c[3]);
    for(int y=0;y<RASTER_H;y++)for(int x=0;x<RASTER_W;x++)canvas[y][x]=col;
}
static V lerp(V l,V r,float f){
#define M(k) .k=l.k+(r.k-l.k)*f
    return (V){M(x),M(s),M(t),M(r),M(g),M(b),M(a)};
#undef M
}
static inline unsigned mix(unsigned d,unsigned c,unsigned a){
    unsigned m=0xff00ff;
    return (((((c&m)-(d&m))*a)>>8)+(d&m)&m)|
           (((((c>>8&m)-(d>>8&m))*a)>>8)+(d>>8&m)&m)<<8;
}
static void row(const struct pgl_state *st,int y,V l,V r,int level){
    int x0=clamp((int)(l.x+.5f),RASTER_W),x1=clamp((int)(r.x+.5f),RASTER_W);
    if(x0>=x1)return;
    float step=1/(r.x-l.x),f=(x0+.5f-l.x)*step;
    unsigned c=pack(l.r,l.g,l.b,l.a),end=pack(r.r,r.g,r.b,r.a);
    struct pgl_tex *t=st->variant==PGL_V_COLOR?NULL:st->tex;
    int u=0,v=0,du=0,dv=0,w=0,h=0;
    if(t&&t->data[level]){
        w=t->w[level];h=t->h[level];
        du=(int)((r.s-l.s)*step*w*65536);dv=(int)((r.t-l.t)*step*h*65536);
        u=(int)((l.s+(r.s-l.s)*f)*w*65536);v=(int)((l.t+(r.t-l.t)*f)*h*65536);
    }
    // The SDK uses one opaque white atlas texel for all solid rectangles.
    if(w && l.s==r.s && l.t==r.t && t->data[level][clamp(v>>16,h-1)*w+clamp(u>>16,w-1)]==0xffffffff)w=0;
    unsigned *p=canvas[y];
    if(!w&&c==end&&st->color_mask==15&&(!st->blend||(c>>24)==255)&&st->blend_src!=GL_ZERO){
        for(int x=x0;x<x1;x++)p[x]=c;
        return;
    }
    for(int x=x0;x<x1;x++,u+=du,v+=dv,f+=step){
        unsigned src=c;
        if(c!=end){V q=lerp(l,r,f);src=pack(q.r,q.g,q.b,q.a);}
        if(w){
            // Filter the white glyph atlas in alpha only.
            int sx=clamp(u>>16,w-1),sy=clamp(v>>16,h-1);
            unsigned *tex=t->data[level];
            unsigned z=tex[sy*w+sx];
            if(t->w[0]>=1024 && (z&0xffffff)==0xffffff){
                int ax=clamp((u-32768)>>16,w-1),ay=clamp((v-32768)>>16,h-1);
                int bx=clamp((u+32768)>>16,w-1),by=clamp((v+32768)>>16,h-1);
                unsigned fu=(u-32768)>>8&255,fv=(v-32768)>>8&255;
                unsigned top=(tex[ay*w+ax]>>24)*(256-fu)+(tex[ay*w+bx]>>24)*fu;
                unsigned bot=(tex[by*w+ax]>>24)*(256-fu)+(tex[by*w+bx]>>24)*fu;
                z=0xffffff|(((top*(256-fv)+bot*fv)>>16)<<24);
            }
            unsigned a=((z>>24)*((src>>24)+1))>>8;
            if(!a&&st->blend&&st->blend_src==GL_SRC_ALPHA)continue;
            unsigned red=(z&255)*((src>>16&255)+1)>>8;
            unsigned green=(z>>8&255)*((src>>8&255)+1)>>8;
            unsigned blue=(z>>16&255)*((src&255)+1)>>8;
            src=a<<24|red<<16|green<<8|blue;
        }
        unsigned dst=p[x],out=src;
        if(st->blend){
            unsigned a=src>>24;a+=a>>7;
            if(st->blend_src==GL_ZERO)out=mix(dst,0,a);
            else if(st->blend_src==GL_ONE_MINUS_DST_ALPHA)out=mix(src,dst,(dst>>24)+1);
            else if(a<256)out=mix(dst,src,a);
        }
        if(st->color_mask==8)out=(dst&0xffffff)|(out&0xff000000);
        if(st->color_mask==7)out=(out&0xffffff)|(dst&0xff000000);
        p[x]=out;
    }
}
void pglb_draw(const struct pgl_state *s,V *v,int n){
    for(;n>=6;n-=6,v+=6){
        V a[]={v[0],v[1],v[2],v[5]};
        float lo=RASTER_H,hi=0;
        for(int j=0;j<4;j++){
            a[j].x=s->vp_x+(1+a[j].x)*(.5f*s->vp_w);
            float y=a[j].y=RASTER_H-s->vp_y-(1+a[j].y)*(.5f*s->vp_h);
            if(y<lo)lo=y;
            if(y>hi)hi=y;
        }
        int level=0;
        if(s->variant!=PGL_V_COLOR&&s->tex){
            float span=__builtin_fabsf(a[2].t-a[0].t)*s->tex->h[0];
            while(span>1.8f*(hi-lo)&&level+1<s->tex->levels&&s->tex->data[level+1]){
                span*=.5f;level++;
            }
        }
        for(int y=clamp((int)(lo+.5f),RASTER_H);y<clamp((int)(hi+.5f),RASTER_H);y++){
            V q[4];int k=0;
            for(int j=0;j<4;j++){
                V b=a[j],c=a[(j+1)&3];
                if((b.y<y+.5f)!=(c.y<y+.5f))
                    q[k++]=lerp(b,c,(y+.5f-b.y)/(c.y-b.y));
            }
            if(k==2){
                int z=q[0].x>q[1].x;
                row(s,y,q[z],q[!z],level);
            }
        }
    }
}
void (*pgl_present_override)(const void*,int,int,int);
int pglb_fx_supported(void){return 0;}
int pglb_fx_fault(void){return 0;}
void pglb_fx_arm(void){}
struct pgl_tex *pglb_fx_backdrop(int a,int b,int c,int d,int e,int f,int fine,float spread){return NULL;}
int pglb_fx_layer_begin(int a,int b,int c,int d,int e,int f,int full){return 0;}
struct pgl_tex *pglb_fx_layer_end(int a,int keep){return NULL;}
