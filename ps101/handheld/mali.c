/* MT6592 / Mali-450 PGL backend. See MALI.md for command references.
 * The application passes clipped triangles. Only the kernel knows the
 * physical layout, power registers and GPU virtual addresses. */
#include "board.h"
#include "services.h"
#include "pgl_backend.h"
#include <stdio.h>
#include <GL/gl.h>
#define UTGARD
#include "mfg.h"
enum { WIDTH=320, HEIGHT=240, TRI_BASE=0x300000, TRI_BYTES=192,
       MAX_TRIS=10000, TEXTURES=0x500000, END=0x1000000 };
static unsigned *stream, count, frames, fault, clear, next=TEXTURES, epoch, scratch;
static int online;
/* One persistent slot per PGL name, plus transient snapshots of textures
 * changed after a draw in the same frame. Recycle only after PP completion. */
struct texture { unsigned epoch, offset, size, used, snapshot, valid, wrap; };
static struct texture cache[16384];
extern void debug_line(const char *);
void mali_stop(void){
    if(online)close_gpu();
    online=0;
    mfg_stop();
}
static int begin(void){
    if(!online||fault)return 0;
    if(next>END-(3<<20)){epoch++;next=TEXTURES;}
    scratch=END;
    stream=begin_tiles(WIDTH/16,HEIGHT/16);
    viewport(&stream,0x43a00000,0x43700000);
    count=0;
    return 1;
}
static unsigned zclear;
static void clear_frame(unsigned mask,unsigned color,float depth){
    if(mask&GL_COLOR_BUFFER_BIT)clear=color;
    if(mask&GL_DEPTH_BUFFER_BIT)zclear=(unsigned)(depth*16777215.f);
}
static void invalidate(struct pgl_tex *t){
    if(t->id<16384)cache[t->id].valid=0;
}
static unsigned texture(struct pgl_tex *t){
    unsigned w=t->w[0],h=t->h[0];
    if(!w||!h||w>4096||h>4096||!t->data[0])return 0;
    if(t->id>=16384)return 0;
    struct texture *e=&cache[t->id];
    unsigned wrap=(t->wrap_s==GL_REPEAT?0:0x2000)|(t->wrap_t==GL_REPEAT?0:0x10000);
    if(e->epoch!=epoch){
        *e=(struct texture){.epoch=epoch,.used=~0u};
    }else if(e->used!=frames && e->snapshot){
        e->snapshot=e->valid=0;
    }
    if(!e->valid||e->wrap!=wrap){
        unsigned bytes=w*h*4;
        unsigned n=(bytes+255)&~255u;
        if(e->used==frames){
            if(n+256>scratch-next)return 0;
            scratch-=n+256;
            e->snapshot=scratch;
        }else if(e->size<bytes){
            if(n+256>scratch-next)return 0;
            e->offset=next;e->size=n;next+=n+256;
        }
        unsigned a=e->snapshot?e->snapshot:e->offset;
        *MEM(a)=VA(a+64);
        tex_desc(MEM(a+64),VA(a+256),w,h,wrap);
        memcpy(MEM(a+256),t->data[0],bytes);
        e->valid=1;e->wrap=wrap;
    }
    e->used=frames;
    return e->snapshot?e->snapshot:e->offset;
}
static unsigned factor_id(unsigned f){
    switch(f){
    case GL_ZERO:return 3; case GL_ONE:return 11;
    case GL_SRC_COLOR:return 0;case GL_ONE_MINUS_SRC_COLOR:return 8;
    case GL_SRC_ALPHA:return 16;case GL_ONE_MINUS_SRC_ALPHA:return 24;
    case GL_DST_ALPHA:return 17;case GL_ONE_MINUS_DST_ALPHA:return 25;
    case GL_DST_COLOR:return 1;case GL_ONE_MINUS_DST_COLOR:return 9;
    default:return 11;
    }
}
static unsigned blend(unsigned src,unsigned dst){
    return 0x0c000012|(src<<6)|(dst<<11)|((src&15)<<16)|((dst&15)<<20);
}
static unsigned avg(float a,float b,float c){
    float k=(a+b+c)*85.f;
    return k>=255?255:k<=0?0:(unsigned)(k+0.5f);
}
static void tri(const struct pgl_state *st,const struct pgl_vtx *v,const float *pos){
    if(fault)return;
    if(count>=MAX_TRIS){fault=1;return;}
    unsigned tex=TEX;
    if(st->variant!=PGL_V_COLOR && st->tex){
        tex=texture(st->tex);
        if(!tex){fault=2;return;}
    }
    unsigned a=TRI_BASE+count++*TRI_BYTES;
    unsigned *rs=MEM(a);
    float *uv=(float*)MEM(a+128);
    memcpy(MEM(a+64),pos,48);
    for(unsigned i=0;i<3;i++){
        uv[2*i]=v[i].s;
        uv[2*i+1]=v[i].t;
    }
    unsigned red=avg(v[0].r,v[1].r,v[2].r),green=avg(v[0].g,v[1].g,v[2].g);
    unsigned blue=avg(v[0].b,v[1].b,v[2].b),alpha=avg(v[0].a,v[1].a,v[2].a);
    unsigned at=st->variant==PGL_V_TEX_ATEST;
    unsigned b=0x003b1ad2;
    if(st->blend){
        /* A constant blend factor cannot also supply a source RGBA value.
         * Use a one-texel sample for fades, damage flashes and particles. */
        if(tex==TEX){
            if(scratch-next<256){fault=2;return;}
            tex=scratch-=256;
            *MEM(tex)=VA(tex+64);
            tex_desc(MEM(tex+64),VA(tex+128),1,1,0x12000);
            *MEM(tex+128)=red|(green<<8)|(blue<<16)|(alpha<<24);
        }
        b=blend(factor_id(st->blend_src),factor_id(st->blend_dst));
    }
    else if((red&green&blue&alpha)!=255)b=blend(2,3);
    rs[0]=blue|(green<<16);rs[1]=red|(alpha<<16);
    rs[2]=b|((unsigned)st->color_mask<<28);
    rs[3]=st->depth_test?((st->depth_func&7)<<1)|st->depth_write:14;
    rs[4]=0xffff0000;rs[5]=rs[6]=0xff000007;
    rs[7]=at?0x00a9ffff:0xffff;rs[8]=at?0xf804:0xf807;
    rs[9]=VA(RELOAD)|6;rs[10]=1;rs[11]=0;
    rs[12]=VA(tex);rs[13]=at?0x4021:0x4321;rs[14]=0;rs[15]=VA(a+128);
    draw_tex(&stream,a,a+64,4);
}
static const uint32_t *submit(void){
    if(!fault&&(!reset_gp()||!reset_pp()||!run_gp(stream)))fault=3;
    if(!fault&&!run_pp(WIDTH,HEIGHT,clear,zclear))fault=4;
    if(fault){
        char msg[60];
        snprintf(msg,sizeof msg,"MALI FALLBACK %u TRI %u TEX %x",fault,count,next);
        debug_line(msg);
        mali_stop();
        return 0;
    }
    sync_bus();
    frames++;
    return MEM(OUTPUT);
}
static const struct mali_ops ops={begin,clear_frame,tri,invalidate,submit};
const struct mali_ops *mali_start(void){
    if(!mfg_start())return 0;
    if(!open_gpu()){close_gpu();mfg_stop();return 0;}
    online=1;frames=fault=count=0;epoch++;next=TEXTURES;
    clear=0xff000000;zclear=0xffffff;
    sampler();
    *MEM(TEX)=VA(DESC);*MEM(0x6000)=~0u;
    tex_desc(MEM(DESC),VA(0x6000),1,1,0x12000);
    return &ops;
}
void mali_report(void){
    char msg[60];
    snprintf(msg,sizeof msg,"MALI %u GPU %u TRI %u KiB %u ERR %u",online,frames,count,(next-TEXTURES)>>10,fault);
    debug_line(msg);
}
