"""Test production PUI1 call boundary (owned memory/BOs, foreground and text)."""
from pathlib import Path
import os,subprocess,tempfile,shlex
r=Path(__file__).resolve().parents[2];s=(r/'src/kernel/abi.c').read_text();a=s.index('_Static_assert(sizeof(struct pin_ui_item)==284');b=s.index('static const struct pin_native_ui_api native_ui_api=',a);code=s[a:b]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "pin_native_ui.h"
#include "pin_abi.h"
#include "guest.h"
#define PROG_MAX_BOS 4
#define PROG_RUNNING 1
struct bo {void*map;uint32_t size;};struct prog_bo{uint32_t handle,flags;struct bo bo;};
struct prog{int slot,state;uint64_t base,size;struct prog_bo*bos;};
static struct prog_bo bos[4];static struct prog p={0,1,0,0,bos},*caller=&p;static unsigned core=1,chore_moved=71;static int bg,front=0,overlay;
static struct prog*P(void){return caller;}static int bgsched_is_bg(struct prog*x){(void)x;return bg;}
static int loader_front(const char**x){(void)x;return front;}static unsigned chore_core_id(void){return core;}static int loader_overlay_active(void){return overlay;}
static int prog_range_ok(const struct prog*p,const void*m,uint64_t n){uint64_t a=(uintptr_t)m;return p&&m&&a>=p->base&&n<=p->size&&a-p->base<=p->size-n;}
static unsigned calls,opens,takes;static const struct pin_ui_item*orig;
int guest_abi_theme_get(struct guest_theme*t){assert(t->size==sizeof *t);t->mode=1;return 0;}
static int native_ui_render_canvas(const struct pin_ui_frame*f,const struct guest_theme*t){assert(t->mode==1&&f->items!=orig);calls++;f->pixels[0]=0xabc;return 0;}
static int native_ui_text_open(struct prog*x,const struct pin_ui_text_request*q){assert(x==&p&&!strcmp(q->initial,"test"));opens++;return 0;}
static int native_ui_text_take(struct prog*x,struct pin_ui_text_result*q){assert(x==&p&&q->size==sizeof *q);takes++;memcpy(q->text,"done",5);return 1;}
static int native_ui_keyboard_present(void){return 1;}
'''
post=r'''
int main(void){
 static struct {struct pin_ui_frame f;struct pin_ui_item item;uint32_t px[64];struct pin_ui_text_request q;struct pin_ui_text_result result;} mem;
 static uint32_t scanout[64],foreign[64];p.base=(uintptr_t)&mem;p.size=sizeof mem;
 mem.f=(struct pin_ui_frame){sizeof mem.f,8,8,8,PIN_UI_FRAME_CLEAR,1,mem.px,&mem.item};orig=&mem.item;
 assert(!a_native_ui_render(&mem.f)&&mem.px[0]==0xabc&&calls==1);
 bos[0]=(struct prog_bo){1,PIN_BO_SCANOUT,{scanout,sizeof scanout}};mem.f.pixels=scanout;
 assert(!a_native_ui_render(&mem.f)&&scanout[0]==0xabc&&calls==2);
 mem.f.pixels=foreign;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);
 mem.f.pixels=scanout+1;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);mem.f.pixels=scanout;
 bos[0].flags=0;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);bos[0].flags=PIN_BO_SCANOUT;
 mem.f.count=65;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);mem.f.count=1;
 mem.f.items=(void*)foreign;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);mem.f.items=&mem.item;
 mem.f.stride=7;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);mem.f.stride=8;
 mem.f.flags=2;assert(a_native_ui_render(&mem.f)==PIN_E_INVAL);mem.f.flags=1;
 caller=0;assert(a_native_ui_render(&mem.f)==PIN_E_ACCES);caller=&p;bg=1;assert(a_native_ui_render(&mem.f)==PIN_E_ACCES);bg=0;
 front=2;assert(a_native_ui_render(&mem.f)==PIN_E_ACCES);front=0;core=2;assert(a_native_ui_render(&mem.f)==PIN_E_ACCES);core=1;
 overlay=1;assert(a_native_ui_render(&mem.f)==PIN_E_BUSY);overlay=0;
 mem.q.size=sizeof mem.q;mem.q.max_len=127;memcpy(mem.q.title,"IP",3);memcpy(mem.q.initial,"test",5);
 assert(!a_native_ui_text_open(&mem.q)&&opens==1&&a_native_ui_keyboard_present()==1);
 mem.q.max_len=128;assert(a_native_ui_text_open(&mem.q)==PIN_E_INVAL);mem.q.max_len=2;assert(a_native_ui_text_open(&mem.q)==PIN_E_INVAL);mem.q.max_len=127;
 memset(mem.q.initial,'x',sizeof mem.q.initial);assert(a_native_ui_text_open(&mem.q)==PIN_E_INVAL);memcpy(mem.q.initial,"test",5);
 mem.q.flags=4;assert(a_native_ui_text_open(&mem.q)==PIN_E_INVAL);mem.q.flags=1;
 mem.result.size=sizeof mem.result;assert(a_native_ui_text_take(&mem.result)==1&&!strcmp(mem.result.text,"done")&&takes==1);
 mem.result.size=0;assert(a_native_ui_text_take(&mem.result)==PIN_E_INVAL);assert(calls==2);
 puts("PUI1 boundary: foreground/core/owned heap and BO/ranges/frame limits/typed text/invalid requests PASS");
}
'''
with tempfile.TemporaryDirectory(prefix='pui-abi-') as td:
 p=Path(td);(p/'test.c').write_text(pre+code+post);exe=p/('test.exe' if os.name=='nt' else 'test');cmd=[os.environ.get('CC','clang'),'-DHOST','-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(r/'src/kernel'),str(p/'test.c'),'-o',str(exe)];subprocess.run(cmd,check=True);subprocess.run([str(exe)],check=True)
