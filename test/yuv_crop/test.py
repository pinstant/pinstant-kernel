"""Compile actual ABI SAND validation/display bodies; no copied implementation."""
from pathlib import Path
import os,subprocess,tempfile,shlex,sys
root=Path(__file__).resolve().parents[2]
s=(subprocess.check_output(['git','show','141de64:src/kernel/abi.c'],cwd=root,text=True) if '--baseline' in sys.argv else (root/'src/kernel/abi.c').read_text());a=s.index('static uint32_t sand_rows(');b=s.index('\n#endif',a)
body=s[a:b]
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pin_abi.h"
#include "vdec/hvs_yuv.h"
struct prog_bo { struct { uint32_t offset; uint64_t size; } bo; };
struct app_plane_set { void *p; uint32_t n; };
static uint32_t width=1920,height=1080;
static struct hvs_yuv captured;
static void hvs_present_app(void *p,uint32_t n,const struct hvs_yuv *y){(void)p;(void)n;captured=*y;}
'''
main=r'''
int main(void){
 _Static_assert(sizeof(struct pin_plane)==56,"plane binary layout");
 struct prog_bo b={{0x20000000,32u<<20}};
 struct app_plane_set set={0};struct pin_plane p={0};
 p.bo_handle=1;p.format=PIN_FMT_NV12_SAND128;p.src_w=1920;p.src_h=1080;
 p.pitch=1632;p.alpha=255;p.flags=PIN_PLANE_BT709|PIN_PLANE_SAND_CODED_ROWS;p._pad=1088;
 assert(sand_plane_ok(&b,&p));show_yuv(&b,&p,&set);
 assert(captured.c_phys==b.bo.offset+1088u*128 && captured.src_h==1080);
 assert(captured.matrix==HVS_YUV_BT709&&!captured.full_range);
 p.src_w=1280;p.src_h=720;p.pitch=1104;p._pad=736;
 assert(sand_plane_ok(&b,&p));show_yuv(&b,&p,&set);
 assert(captured.c_phys==b.bo.offset+736u*128 && captured.src_h==720);
 // Legacy layouts may pad each column; UV stays after align8(visible height).
 p.flags=PIN_PLANE_FULL_RANGE;p._pad=0xdeadbeef;p.pitch=1200;
 assert(sand_plane_ok(&b,&p));show_yuv(&b,&p,&set);
 assert(captured.c_phys==b.bo.offset+720u*128 && captured.full_range);
 // Unpadded coded=visible stays equivalent between both representations.
 p.flags=PIN_PLANE_SAND_CODED_ROWS;p._pad=720;assert(sand_plane_ok(&b,&p));
 show_yuv(&b,&p,&set);assert(captured.c_phys==b.bo.offset+720u*128);
 p._pad=0;assert(!sand_plane_ok(&b,&p));p._pad=712;assert(!sand_plane_ok(&b,&p));
 p._pad=721;assert(!sand_plane_ok(&b,&p));p._pad=4104;assert(!sand_plane_ok(&b,&p));
 p._pad=736;p.pitch=1103;assert(!sand_plane_ok(&b,&p));p.pitch=1104;
 p.flags|=8;assert(!sand_plane_ok(&b,&p));p.flags&=~8u;
 p.bo_offset=1;assert(!sand_plane_ok(&b,&p));p.bo_offset=0;
 b.bo.size=1280u*1104-1;assert(!sand_plane_ok(&b,&p));b.bo.size=32u<<20;
 p.src_w=4097;assert(!sand_plane_ok(&b,&p));p.src_w=0;assert(!sand_plane_ok(&b,&p));
 puts("production SAND: coded1088/visible1080, coded736/visible720 UV bases, legacy padded pitch,56B layout and malformed/bounds passed");
}
'''
if '--baseline' in sys.argv:
 main=r'''
int main(void){
 struct prog_bo b={{0x20000000,32u<<20}};struct app_plane_set set={0};
 struct pin_plane p={0};p.src_w=1920;p.src_h=1080;p.pitch=1632;p.flags=PIN_PLANE_BT709;
 assert(sand_plane_ok(&b,&p));show_yuv(&b,&p,&set);
 assert(captured.c_phys==b.bo.offset+1080u*128&&captured.c_phys!=b.bo.offset+1088u*128);
 printf("baseline actual1080 vs coded1088: UV address%llu, expected%llu (1024bytes early per column)\n",(unsigned long long)captured.c_phys,(unsigned long long)(b.bo.offset+1088u*128));
 p.src_w=1280;p.src_h=720;p.pitch=1104;assert(sand_plane_ok(&b,&p));show_yuv(&b,&p,&set);
 assert(captured.c_phys==b.bo.offset+720u*128&&captured.c_phys!=b.bo.offset+736u*128);
 puts("baseline actual720 vs coded736: chroma2048bytes early per column reproduced");
}
'''

with tempfile.TemporaryDirectory(prefix='sand-crop-') as tmp:
 p=Path(tmp);(p/'test.c').write_text(preamble+body+main)
 exe=p/('test.exe' if os.name=='nt' else 'test')
 subprocess.run([os.environ.get('CC','clang'),'-O1','-g','-Wall','-Wextra','-Werror','-DUSE_VDEC=1',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(root/'src/kernel'),str(p/'test.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
