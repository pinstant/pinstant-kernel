"""Production assigned-player access guard, without reading any real devices."""
from pathlib import Path
import subprocess
import tempfile
r = Path(__file__).resolve().parents[2]
s = (r/'src/kernel/abi.c').read_text()
a = s.index('static int prog_range_ok(')
b = s.index('static uint64_t us_now', a)
bounds = s[a:b]
a = s.index('static int a_input_player(')
b = s.index('static int a_remote_status', a)
pre = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pin_abi.h"
#include "input_player_abi.h"
#include "inputdev.h"
#include "legacy_input.h"
#define PROG_RUNNING 1
struct prog { uint64_t base,size; int state,slot,app_type; };
static struct prog *caller;
static int background,front=2,overlay,calls,polls,visible;
static struct legacy_input legacy;
static void poll_input(struct prog*p){assert(p);polls++;}
static struct legacy_input*route(struct prog*p){assert(p);return &legacy;}
static int media_serial(void){return 0;}
void legacy_input_visible(struct legacy_input*l,unsigned player,struct input_player_state*out,int media){assert(l==&legacy&&player==7&&out->devices==3&&!media);visible++;}
static struct prog *P(void) { return caller; }
static int bgsched_is_bg(struct prog *p) { (void)p; return background; }
static int loader_front(const char **id) { (void)id; return front; }
static int loader_overlay_active(void) { return overlay; }
static int live;
static int live_overlay_input_owned(struct prog *p){return p==caller && live && overlay;}
int inputdev_player(unsigned player,struct input_player_state *out) {
 assert(player==7); memset(out,0,sizeof *out); out->size=sizeof *out;
 out->devices=3;out->mouse_x=-123;calls++;return 0;
}
'''
post = r'''
int main(void) {
 struct pin_player_state out={.size=sizeof out};
 struct prog p={(uintptr_t)&out,sizeof out,PROG_RUNNING,2,PIN_APP_GAME};
 assert(a_input_player(7,&out)==PIN_E_ACCES);
 caller=&p; background=1; assert(a_input_player(7,&out)==PIN_E_ACCES);
 background=0;front=1;assert(a_input_player(7,&out)==PIN_E_ACCES);
 front=2;overlay=1;assert(a_input_player(7,&out)==PIN_E_ACCES);
 live=1;out.devices=3;out.mouse_x=77;
 assert(!a_input_player(7,&out)&&out.size==sizeof out&&!out.devices&&!out.mouse_x&&!polls&&!calls);
 live=0;overlay=0;p.state=2;assert(a_input_player(7,&out)==PIN_E_ACCES);
 p.state=PROG_RUNNING;assert(a_input_player(8,&out)==PIN_E_INVAL);
 assert(a_input_player(0,0)==PIN_E_INVAL);
 p.size--;assert(a_input_player(7,&out)==PIN_E_INVAL);p.size++;
 out.size--;assert(a_input_player(7,&out)==PIN_E_INVAL);out.size++;
 assert(!calls);assert(!a_input_player(7,&out));
 assert(calls==1 && polls==1 && visible==1 && out.size==112 && out.devices==3 && out.mouse_x==-123);
 p.app_type=PIN_APP_SHELL;assert(!a_input_player(7,&out));assert(calls==2&&polls==1&&visible==1);
 puts("player ABI: foreground/overlay/background gate, bounds/size and backend copy passed");
}
'''
with tempfile.TemporaryDirectory(prefix='player-abi-') as d:
    c=Path(d)/'test.c'; exe=Path(d)/'test.exe'
    c.write_text(pre+bounds+s[a:b]+post)
    subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-I'+str(r/'src/kernel'),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
