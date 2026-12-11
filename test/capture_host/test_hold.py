"""Exercise the actual transition compositor and foreground-owner release guard."""
from pathlib import Path
import subprocess
import tempfile
r=Path(__file__).resolve().parents[2]
s=(r/'src/kernel/abi.c').read_text()
a=s.index('static struct prog *display_owner;')
b=s.index('\n}',a)+2
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "display_hold.h"
struct prog {int slot;};
static int releases;
void hvs_release_app(void){releases++;}
'''
post=r'''
int main(void){
 struct prog shell={1},guest={2},background={3};
 display_owner=&shell;
 release_main_display(&guest);release_main_display(&background);
 assert(display_owner==&shell && releases==0);
 release_main_display(&shell);assert(!display_owner&&releases==1);
 release_main_display(&shell);assert(releases==1);
 uint32_t dst[4][6],base[2][2]={{0xff0000ff,0xff00ff00},{0xffff0000,0xffffffff}};
 uint32_t over[2][2]={{0x80ffffff,0x00000000},{0xff000000,0xffff0000}};
 memset(dst,0x5a,sizeof dst);
 struct hvs_plane p[2]={{base,2,2,8,0,0,4,4,4095,-1,0},
                       {over,2,2,8,-1,1,2,2,4095,-1,1}};
 display_hold_rgb(dst,4,4,24,p,2);
 assert(dst[0][0]==0xff0000ff && dst[0][3]==0xff00ff00);
 assert(dst[1][0]==0xff0000ff && dst[2][0]==0xffff0000 && dst[3][3]==0xffffffff);
 assert(dst[0][4]==0x5a5a5a5a && dst[3][5]==0x5a5a5a5a);
 p[1].x=1;p[1].y=1;display_hold_rgb(dst,4,4,24,p,2);
 assert(dst[1][1]==0xff8080ff && dst[1][2]==0xff00ff00 && dst[2][1]==0xff000000);
 display_hold_rgb(dst,4,4,24,p,0);assert(dst[0][0]==0xff17151d && dst[3][3]==0xff17151d);
 puts("display hold: owner isolation, latch-once release, scale, clipping, alpha, stride and neutral fallback passed");
}
'''
with tempfile.TemporaryDirectory(prefix='display-hold-') as d:
 p=Path(d)/'test.c'; e=Path(d)/'test.exe';p.write_text(pre+s[a:b]+post)
 subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-I'+str(r/'src/kernel'),str(p),str(r/'src/kernel/display_hold.c'),'-o',str(e)],check=True)
 subprocess.run([str(e)],check=True)
