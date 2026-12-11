"""Exercise production SD safe-point chunking and debug ownership guards."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
s=(ROOT/'src/kernel/emmc2.c').read_text();a=s.index('static int xfer(');b=s.index('\nint emmc2_read',a)
pre=r"""
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define MAX_BLOCKS 65535u
#define R_BLKSIZECNT 0
#define TM_DAT_READ 1
#define TM_MULTI 2
#define TM_BLKCNT_EN 4
#define TM_AUTO_CMD12 8
#define RSP_R1 16
#define CMD_ISDATA 32
#define E_IO -1
#define E_TIMEOUT -2
static struct { int ready,sdhc; } c={1,1};
static struct { int state; } async_write;
static int active,commands,paints,in_command,fail;
static unsigned last_n;
static int boot_motion_io_active(void){return active;}
static void boot_motion_poll(void){assert(!in_command);paints++;}
static void set_err(const char*s,uint32_t n){(void)s;(void)n;}
static int emmc2_write_poll(void){return 0;}
static void wr(unsigned r,unsigned v){(void)r;last_n=v>>16;}
static int cmd(unsigned i,unsigned a,unsigned r,unsigned t,void*p){(void)i;(void)a;(void)r;(void)t;(void)p;commands++;if(fail)return E_IO;in_command=1;return 0;}
static int data_phase(uint8_t*b,unsigned n,unsigned z,int w){(void)b;(void)z;(void)w;assert(in_command&&n==last_n);assert(!active||n<=128);in_command=0;return 0;}
static int emmc2_alive(void){return 1;}
static void recover(void){in_command=0;}
"""
post=r"""
int main(void){
 uint8_t *b=(uint8_t*)(uintptr_t)0x100000;
 active=1;assert(!xfer(0,1000,b,0));assert(commands==8&&paints==8);
 commands=paints=0;active=0;assert(!xfer(0,1000,b,0));assert(commands==1&&!paints);
 commands=paints=0;active=1;assert(!xfer(0,257,b,1));assert(commands==3&&paints==3);
 commands=paints=0;fail=1;assert(xfer(0,128,b,0)==E_IO);assert(commands==2&&!paints);
 puts("SD boot paint only after completed <=64KiB commands; no changes after release/errors");
}
"""
def compile_run(text,name):
 with tempfile.TemporaryDirectory(prefix='boot-guard-') as d:
  p=Path(d)/(name+'.c');e=Path(d)/(name+'.exe');p.write_text(text)
  subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror',str(p),'-o',str(e)],check=True);subprocess.run([str(e)],check=True)
compile_run(pre+s[a:b]+post,'sd')
s=(ROOT/'src/kernel/dbg.c').read_text();a=s.index('void dbg_draw(void)');b=s.index('\n// Fatal path',a);c=s.index('void dbg_panic_show(void)',b);e=s.index('\nstatic void draw_box',c)
pre=r"""
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define DBG_LINES 16
#define DBG_LH 18
#define OV_W 1184
#define OV_SLOT 2
static unsigned char data[4096],*fb=data;
static unsigned width=640,height=360,pitch=2560,ovbuf[4096];
static int owned,nlines=1,ov_mode,ov_shown,ov_dirty=1,dbg_on,draws,writes;
static int boot_motion_owns_display(void){return owned;}
static int dbg_visible(void){return 1;}
static int box_height(void){return 300;}
static void draw_box(int x,int y){(void)x;(void)y;draws++;}
static void hvs_set_overlay(int i,const void*b,unsigned w,unsigned h,unsigned p,int x,int y){(void)i;(void)b;(void)w;(void)h;(void)p;(void)x;(void)y;writes++;}
static void hvs_present_scaled(const void*b,unsigned w,unsigned h,unsigned p){(void)b;(void)w;(void)h;(void)p;writes++;}
static void dcache_clean_range(const void*p,unsigned long n){(void)p;(void)n;}
static void fb_begin_frame(void){}
static void fb_present(void){writes++;}
static void fillRect(int x,int y,int w,int h,unsigned c){(void)x;(void)y;(void)w;(void)h;(void)c;writes++;}
"""
post=r"""
int main(void){owned=1;dbg_draw();assert(!draws&&!writes);owned=0;dbg_draw();assert(draws==1);owned=1;dbg_panic_show();assert(draws==2&&writes==4);puts("debug drawing suppressed during boot; normal and fatal panic drawing preserved");}
"""
compile_run(pre+s[a:b]+s[c:e]+post,'debug')
