"""Render the production watcher dialog and capture its HVS metadata. GPL-2.0+."""
from pathlib import Path
import os,subprocess,tempfile
from PIL import Image
r=Path(__file__).resolve().parents[2];s=(r/'src/kernel/watch.c').read_text();a=s.index('static void dlg_draw(');b=s.index('void net_kernel_frame(void)',a)
pre=r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#include "watch.h"
#include "sysui_draw.h"
#define DW 600
#define DH 220
#define DLG_SLOT 3
static uint32_t *dlg_px;
static unsigned width=1920,height=1080,cleaned;
static void dcache_clean_range(const void *p,size_t n) {assert(p==dlg_px);cleaned=(unsigned)n;}
static void hvs_set_overlay_argb(int slot,int on) {assert(slot==3 && on==1);}
static void hvs_set_overlay(int slot,const void *buf,unsigned w,unsigned h,unsigned pitch,int x,int y)
{assert(slot==3 && buf==dlg_px && w==600 && h==220 && pitch==2400 && x==660 && y==430);}
static void hvs_refresh(void) {}
'''
post=r'''
int main(int argc,char **argv) {
 (void)argc;uint32_t *raw=malloc(DW*DH*4+128);assert(raw);
 dlg_px=(uint32_t*)(((uintptr_t)raw+63)&~(uintptr_t)63);
 for(int sel=0;sel<2;sel++) {
  dlg_draw("Hang Test",sel,30-sel);
  assert(cleaned==DW*DH*4 && !(dlg_px[0]>>24) && (dlg_px[DW*100+300]>>24)==255);
  char path[1024];snprintf(path,sizeof path,"%s-%d.ppm",argv[1],sel);FILE *f=fopen(path,"wb");assert(f);
  fprintf(f,"P6\n%d %d\n255\n",DW,DH);
  for(int i=0;i<DW*DH;i++){unsigned v=dlg_px[i];unsigned char p[3]={v>>16,v>>8,v};fwrite(p,1,3,f);}fclose(f);
 }
 free(raw);puts("watch dialog: actual renderer, bounds/alpha, cache extent and HVS geometry passed");
}
'''
out=Path(os.environ.get('WATCH_RENDER_OUT') or tempfile.mkdtemp(prefix='watch-render-'));out.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix='watch-render-') as d:
 p=Path(d)/'test.c';exe=Path(d)/'test.exe';p.write_text(pre+s[a:b]+post)
 subprocess.run(['clang','-std=c11','-O1','-Wall','-Wextra','-Werror','-D_CRT_SECURE_NO_WARNINGS','-DWATCH_HOST','-DGUEST_HOST','-I'+str(r/'src/kernel'),str(p),*[str(r/x) for x in ['src/kernel/watch.c','src/kernel/sysui_draw.c','src/kernel/sysui_font.c','src/kernel/guest.c','src/ui/ui_atlas.c','src/lib/json.c']],'-o',str(exe)],check=True)
 subprocess.run([str(exe),str(out/'dialog')],check=True)
for p in out.glob('*.ppm'):Image.open(p).save(p.with_suffix('.png'))
