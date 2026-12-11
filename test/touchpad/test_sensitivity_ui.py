"""Exercise the real device submenu navigation with the real persistent registry."""
from pathlib import Path
import os, subprocess, tempfile, shlex
root=Path(__file__).resolve().parents[2]
src=(root/'src/kernel/sysui_devices.c').read_text()
code=src[src.index('static int base_actions(void)'):src.index('static void opt_draw(')]
pre=r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "inputdev.h"
#include "bt_manage.h"
enum {SU_UP=1,SU_DOWN=2,SU_LEFT=4,SU_RIGHT=8,SU_OK=16,SU_BACK=32};
struct row{struct input_device d;struct bt_device_info bt;int bluetooth;};
static struct row selected;static int opt_focus,confirm_focus,confirmation,pushes,pops,dirty,actions;static char note[128];
static void su_list_nav(unsigned n,int*f,int c){if(n&SU_UP)*f=(*f+c-1)%c;if(n&SU_DOWN)*f=(*f+1)%c;}
static void su_push(const void*p){assert(p==&confirmation);pushes++;}
static void su_pop(void){pops++;}static void su_dirty(void){dirty++;}
int bt_device_action(const uint8_t a[6],int op){(void)a;(void)op;actions++;return 0;}
static int vinput_device_disconnect(uint32_t id){(void)id;actions++;return 0;}
static int usbhid_device_active(uint32_t id,int on){(void)id;(void)on;actions++;return 0;}
'''
post=r'''
int main(void){
 uint32_t a=inputdev_pad_bind(0,"bt:controller",IDEV_BT,0x054c,0x09cc,"DS4");
 assert(inputdev_pad_touch_speed(0)==75);assert(!inputdev_get(a,&selected.d));
 selected.bluetooth=selected.bt.paired=selected.bt.connected=selected.bt.supported=1;build_settings();
 assert(action_count()==5&&!strcmp(action_name(0),"Disconnect")&&!strcmp(action_name(1),"Forget device")&&!strcmp(action_name(2),"Player")&&
        !strcmp(action_name(3),"Button layout")&&!strcmp(action_name(4),"Touchpad sensitivity"));
 {char v[40];assert(!strcmp(setting_value(2,v,40),"Auto (Player 1)")&&!strcmp(setting_value(3,v,40),"Xbox (A bottom)")&&!strcmp(setting_value(4,v,40),"75%"));}
 for(int i=0;i<4;i++)opt_input(SU_DOWN,0);
 assert(opt_focus==4);
 opt_input(SU_LEFT,0);assert(selected.d.touch_speed==70);
 for(int i=0;i<40;i++)opt_input(SU_LEFT,0);
 assert(selected.d.touch_speed==25&&inputdev_pad_touch_speed(0)==25);
 for(int i=0;i<40;i++)opt_input(SU_RIGHT,0);
 assert(selected.d.touch_speed==150&&inputdev_pad_touch_speed(0)==150);
 opt_input(SU_OK,0);assert(selected.d.touch_speed==25&&pushes==0&&pops==0&&actions==0&&dirty>0);
 opt_focus=1;opt_input(SU_OK,0);assert(pushes==1&&actions==0); // forget still confirms
 uint32_t b=inputdev_connect("usb:keyboard",IDEV_KEYBOARD,IDEV_USB,0,1,2,"Keyboard",1);
 selected.bluetooth=0;assert(!inputdev_get(b,&selected.d));build_settings();
 assert(action_count()==3&&!strcmp(action_name(0),"Disable input")&&!strcmp(action_name(1),"Player")&&!strcmp(action_name(2),"Keyboard layout"));
 opt_focus=0;opt_input(SU_OK,0);assert(actions==1&&pops==1);
 puts("Device submenu: per-DS4 setting, clamp, live apply, normal actions preserved PASS");
}
'''
with tempfile.TemporaryDirectory(prefix='ds4-ui-') as td:
 p=Path(td);(p/'test.c').write_text(pre+code+post);exe=p/('test.exe' if os.name=='nt' else 'test')
 c=[os.environ.get('CC','clang'),'-DHOST','-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(root/'src/kernel'),str(p/'test.c'),str(root/'src/kernel/inputdev.c'),str(root/'src/kernel/keylayout.c'),'-o',str(exe)]
 subprocess.run(c,check=True);subprocess.run([str(exe)],check=True)
