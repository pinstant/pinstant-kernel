"""Exercise production plane enumeration and screenshot handler with a host sink."""
from pathlib import Path
import os, subprocess, tempfile, shlex
root = Path(__file__).resolve().parents[2]
def section(file, start, end):
    text = (root / file).read_text()
    return text[text.index(start):text.index(end, text.index(start))]
header = section('src/kernel/hvs.h', 'struct hvs_plane {', 'int  hvs_planes')
planes = section('src/kernel/hvs.c', 'static int capture_guest', '// The mailbox path presented')
shot = section('src/net/remote.c', '#define SHOT_MAX_BYTES', '// ------------------------------------------------------------ input')
preamble = r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#define USE_VDEC 1
#define FG_SHOT 12
#define NOV 12
#define OV_XFER 11
#define OV_OSK 9
#define OV_DEVVER 10
#define OV_POINTER 5
#define OV_NOTICE 6
#define OV_FPS 7
#define OV_GUIDE 8
#define P_SHOT 1
#define C_SEND 1
static unsigned scr_w=12,scr_h=6,scr_pitch=48,main_w=8,main_h=6,main_pitch=32;
static int main_is_yuv;
static int ch=1,n_ap=1,g_above,g_x=9,g_y=1,g_argb=1;
static unsigned g_w=2,g_h=2,g_pitch=8,g_scrim;
static uint32_t mainbuf[48], overlay[12], guest[4],g_black[256];
static const void *main_src=mainbuf,*last_flip=mainbuf,*g_buf;
static const void *ov_buf[NOV];
static unsigned ov_w[NOV],ov_h[NOV],ov_pitch[NOV];
static int ov_x[NOV],ov_y[NOV],ov_argb[NOV];
struct app { uintptr_t addr; unsigned sw,sh,pitch; int x,y; unsigned dw,dh,a12; int argb; };
static struct app ap[4];
static int hvs_main_frame(const void **p,unsigned *w,unsigned *h,unsigned *pitch) { *p=mainbuf;*w=scr_w;*h=scr_h;*pitch=scr_pitch;return 0; }
static void hvs_screen_size(unsigned *w,unsigned *h) {*w=scr_w;*h=scr_h;}
static void inval_range(const void *p,size_t n) {(void)p;(void)n;}
struct rconn { char *query; uint8_t *shot_own; const uint8_t *shot; unsigned shot_w,shot_h,shot_pitch,shot_scale,shot_y,shot_x; int prod,state; uint64_t prod_left; };
static int result,net_core,posted,cache_ok,stale_header,fail_malloc;
static void *capture_malloc(size_t n){return fail_malloc?0:malloc(n);}
#define malloc capture_malloc
static int network_core(void){return net_core;}
static int fg_submit(struct rconn*c,int kind){(void)c;assert(kind==FG_SHOT);posted++;return 0;}
static int view_snapshot_copy(uint8_t **p,unsigned*w,unsigned*h,uint32_t*a){if(!cache_ok)return -1;*p=malloc(16);assert(*p);memset(*p,0x5a,16);*w=*h=2;*a=42;return 0;}
static int qparam(const char *q,const char *key,char *v,size_t n) { if(q && !strcmp(q,"cached=1") && !strcmp(key,"cached")){snprintf(v,n,"1");return 0;} if(q && !strcmp(key,"plane")) {snprintf(v,n,"0"); return 0;} return -1; }
static void reply_err(struct rconn*c,int s,const char*m) {(void)c;(void)m;result=s;}
static void reply(struct rconn*c,int s,const char*t,const char*m) {(void)c;(void)t;(void)m;result=s;}
static void begin_resp(struct rconn*c,int s,const char*t,uint64_t n) {(void)c;(void)t;(void)n;result=s;}
static void outf(struct rconn*c,const char*f,...) {(void)c;if(strstr(f,"X-Capture-Stale"))stale_header++;}
'''
view = r'''
/* Agent D: the view set (hvs.c capture_view), faked: one plane when shown. */
static int view_under, view_shown;
static uint32_t viewbuf[4];
static int capture_view(struct hvs_plane *p, int n, int max) {
    if (view_shown && n < max) p[n++] = (struct hvs_plane){ viewbuf, 2, 2, 8, 1, 1, 4, 4, 0xFFF, -3, 0 };
    return n;
}
'''
tests = r'''
int main(void) {
    for(int i=0;i<48;i++) mainbuf[i]=0x0000ff;
    for(int i=0;i<12;i++) overlay[i]=0x00ff00;
    for(int i=0;i<4;i++) guest[i]=0x80ff0000;
    ap[0]=(struct app){(uintptr_t)mainbuf,8,6,32,2,0,8,6,4095,0};
    ov_buf[3]=overlay;ov_w[3]=4;ov_h[3]=3;ov_pitch[3]=16;ov_x[3]=10;ov_y[3]=0;
    struct hvs_plane p[16]; int n=hvs_planes(p,16);
    assert(n==2 && p[1].sw==2 && p[1].pitch==16); /* cropped sliding overlay */
    struct rconn c={0}; h_shot(&c);
    assert(result==200 && c.shot_w==12 && c.shot_h==6);
    uint32_t *b=(uint32_t*)c.shot;
    assert(b[0]==0 && b[2]==0xff && b[11]==0xff00 && b[5*12+11]==0); free(c.shot_own);
    g_buf=guest;g_scrim=2048;g_above=1;n=hvs_planes(p,16);
    assert(n==4 && p[2].overlay==-2 && p[3].argb==1);
    h_shot(&c);b=(uint32_t*)c.shot;
    assert(b[1*12+10]==0x803f00); /* red guest over dimmed green overlay */
    assert(b[2]==0x7f); free(c.shot_own);
    g_above=0;n=hvs_planes(p,16);assert(n==4 && p[1].overlay==-2 && p[3].overlay==3);
    n=hvs_planes(p,1);assert(n==1); /* bounded output */
    /* the view set: under the program's planes (the dashboard's hole) or over them; never the "main" plane */
    view_shown=1;view_under=1;n=hvs_planes(p,16);assert(n==5 && p[0].overlay==-3 && p[1].overlay==-1 && p[0].dw==4);
    view_under=0;n=hvs_planes(p,16);assert(n==5 && p[0].overlay==-1 && p[1].overlay==-3 && p[2].overlay==-2);
    n=hvs_planes(p,1);assert(n==1 && p[0].overlay==-1);
    view_under=1;n=hvs_planes(p,1);assert(n==1 && p[0].overlay==-3);
    main_is_yuv=1;n=hvs_planes(p,16);for(int i=0;i<n;i++)assert(p[i].overlay!=-3); /* not over decoded video: build() does not show it there */
    main_is_yuv=0;view_shown=0;view_under=0;
    ov_buf[6]=overlay;ov_w[6]=1;ov_h[6]=1;ov_pitch[6]=16;ov_x[6]=2;ov_y[6]=0;
    n=hvs_planes(p,16);assert(p[n-1].overlay==6); /* persistent notice above the guest */
    ov_buf[6]=0;
    ov_buf[7]=overlay;ov_w[7]=1;ov_h[7]=1;ov_pitch[7]=16;ov_x[7]=3;ov_y[7]=0;
    ov_argb[7]=1;n=hvs_planes(p,16);assert(p[n-1].overlay==7 && p[n-1].argb);
    ov_buf[5]=overlay;ov_w[5]=1;ov_h[5]=1;ov_pitch[5]=16;ov_x[5]=4;ov_y[5]=0;
    n=hvs_planes(p,16);assert(p[n-2].overlay==7 && p[n-1].overlay==5);
    ov_buf[5]=ov_buf[7]=0;
    c.query="plane=0";h_shot(&c);assert(c.shot_w==8 && c.shot_h==6);free(c.shot_own);
    g_buf=0;g_scrim=0;ov_buf[3]=0;n_ap=0;main_w=4;main_h=3;main_pitch=16;
    c.query=0;h_shot(&c);assert(c.shot_w==12 && c.shot_h==6);free(c.shot_own);
    main_is_yuv=1;main_src=(const void*)1;last_flip=(const void*)1;
    assert(hvs_planes(p,16)==0); /* never substitute stale RGB behind decoded video */
    ov_buf[3]=overlay;assert(hvs_planes(p,16)==1 && p[0].overlay==3);
    main_is_yuv=0;main_src=mainbuf;last_flip=mainbuf;n_ap=1;
    uint32_t *padded=malloc(20);assert(padded);padded[0]=1;padded[1]=2;padded[3]=3;padded[4]=4;
    ap[0]=(struct app){(uintptr_t)padded,2,2,12,0,0,2,2,4095,0};
    c.query="plane=0";h_shot(&c);assert(result==200&&c.shot_pitch==8&&((uint32_t*)c.shot)[3]==4);free(c.shot_own);
    fail_malloc=1;h_shot(&c);assert(result==503&&!c.shot_own);fail_malloc=0;free(padded);
    net_core=1;int old=result;h_shot(&c);assert(posted==1&&result==old);
    c.query="cached=1";h_shot(&c);assert(result==503&&posted==1);
    cache_ok=1;h_shot(&c);assert(result==200&&posted==1&&stale_header==1&&c.shot[15]==0x5a);free(c.shot_own);
    puts("capture: YUV omitted, fresh NET requests queued; full canvas, cropped overlay, guest order/alpha, plane source and scaled single plane passed");
}
'''
with tempfile.TemporaryDirectory(prefix='capture-host-') as temp:
    src=Path(temp)/'capture.c'; exe=Path(temp)/'capture-test.exe'
    src.write_text(preamble+header+view+planes+shot+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-O1','-Werror',*shlex.split(os.environ.get('SANITIZE','')),str(src),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
