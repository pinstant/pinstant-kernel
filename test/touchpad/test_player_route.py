"""Actual touchpad glue + input registry/legacy routing, synthetic DS4 reports only."""
from pathlib import Path
import subprocess,tempfile,os,shlex
root=Path(__file__).resolve().parents[2];source=(root/'src/kernel/touchpad.c').read_text();start=source.index('static struct tpad pads[');end=source.rindex('#endif')
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "touchpad.h"
#include "inputdev.h"
#include "legacy_input.h"
#include "pin_abi.h"
#include "gamepad.h"
#include "vinput.h"
typedef struct {char touchpad[8];}game_info_t;
static int takes;static unsigned generation=1,now_ms=1000;
static int loader_front(const char**id){*id="test.app";return 1;}
static uint32_t games_generation(void){return generation;}
static int games_find(const char*id){(void)id;return 0;}
static int games_internal(int i,game_info_t*out,int a,int b,int c){(void)i;(void)a;(void)b;(void)c;snprintf(out->touchpad,sizeof out->touchpad,"%s",takes?"app":"mouse");return 0;}
static uint64_t read_cntpct(void){return (uint64_t)now_ms*1000;}
static uint64_t read_cntfrq(void){return 1000000;}
static int global_x,global_y,global_wheel,global_calls;static unsigned global_buttons;
void vinput_hw_mouse(int type,int code,int value,int value2){global_calls++;if(type==VEV_MOUSE_MOVE){global_x+=value;global_y+=value2;}if(type==VEV_MOUSE_WHEEL)global_wheel+=value;if(type==VEV_MOUSE_BUTTON){if(value)global_buttons|=1u<<code;else global_buttons&=~(1u<<code);}}
void pointer_touch_contact(int slot,int active){assert(slot>=0&&slot<8);(void)active;}
void padmedia_reset_slot(unsigned slot){(void)slot;}
static int right_down,right_up,legacy_moves,legacy_wheel;
static void emitted(void*ctx,int type,int device,int code,int value,int value2){(void)ctx;(void)device;(void)value2;if(type==PIN_EV_MOUSE_BUTTON&&code==1){if(value)right_down++;else right_up++;}if(type==PIN_EV_MOUSE_MOVE)legacy_moves++;if(type==PIN_EV_MOUSE_WHEEL)legacy_wheel+=value;}
static void pad_emitted(void*ctx,const struct pm_event*event){(void)ctx;(void)event;}
void gamepad_touch_hook(int,const uint8_t*,unsigned);
static uint8_t report[64];static uint16_t stamp;
static void sample(int slot,int click,int x0,int y0,int x1,int y1){
 memset(report,0,sizeof report);report[0]=1;report[7]=click?2:0;stamp+=750;report[10]=stamp;report[11]=stamp>>8;report[33]=1;
 int xs[2]={x0,x1},ys[2]={y0,y1};for(int i=0;i<2;i++){uint8_t*f=report+35+i*4;if(xs[i]<0){f[0]=128;continue;}f[0]=i;f[1]=xs[i];f[2]=(xs[i]>>8)|((ys[i]&15)<<4);f[3]=ys[i]>>4;}
 now_ms+=4;gamepad_touch_hook(slot,report,sizeof report);
}
'''
post=r'''
int main(void){
 uint32_t pad=inputdev_pad_bind(0,"usb:ds4",IDEV_USB,0x054c,0x05c4,"DS4");assert(pad);assert(!inputdev_assign(pad,2));
 int16_t axis[6]={1234};inputdev_pad(0,1,axis,PAD_KIND_PS4,IDEV_USB);
 uint32_t mouse=inputdev_connect("mouse",IDEV_MOUSE,IDEV_USB,1,1,2,"Mouse",2);assert(mouse);
 struct input_player_state p,other;struct legacy_input legacy;uint8_t keys[32]={0};legacy_input_reset(&legacy);
 touchpad_foreground_frame();sample(0,0,-1,0,-1,0);assert(!inputdev_player(1,&p)&&p.flags==5&&p.devices==2&&p.buttons==1&&p.axis[0]==1234);
 legacy_input_sample(&legacy,keys,0,emitted,pad_emitted);
 sample(0,0,100,100,-1,0);sample(0,0,110,95,-1,0);assert(global_x>0&&global_y<0);
 assert(!inputdev_player(1,&p)&&p.mouse_x==global_x&&p.mouse_y==global_y);assert(!inputdev_player(0,&other)&&!other.mouse_x&&!other.mouse_y);
 legacy_input_sample(&legacy,keys,0,emitted,pad_emitted);assert(!legacy_moves); /* P2 must not leak to old P1 mouse */
 inputdev_mouse(mouse,5,6,-1,1);sample(0,0,-1,0,-1,0);sample(0,0,200,100,300,100);sample(0,0,200,196,300,196);assert(global_wheel==2);
 sample(0,0,-1,0,-1,0); /* moved too far to count as tap */
 sample(0,0,200,200,300,200);sample(0,0,-1,0,-1,0); /* right tap, down+up same report */
 assert(!inputdev_player(1,&p)&&p.mouse_buttons==3&&p.mouse_x==global_x+5&&p.mouse_wheel==1);
 assert(!inputdev_player(1,&p)&&p.mouse_buttons==1); /* touch tap consumed once; real mouse stays held */
 assert(!inputdev_player_legacy(1,&p)&&p.mouse_buttons==3);assert(!inputdev_player_legacy(1,&p)&&p.mouse_buttons==1); /* independent tap cursor */
 assert(!inputdev_assign(pad,1));sample(0,0,100,100,-1,0);sample(0,0,120,110,-1,0);
 assert(!inputdev_player(0,&p)&&(p.flags&4)&&p.mouse_x>0);assert(!inputdev_player(1,&other)&&other.mouse_buttons==1);
 legacy_input_sample(&legacy,keys,0,emitted,pad_emitted);sample(0,0,120,110,200,110);sample(0,0,-1,0,-1,0);
 legacy_input_sample(&legacy,keys,0,emitted,pad_emitted);assert(right_down==1);legacy_input_sample(&legacy,keys,0,emitted,pad_emitted);assert(right_up==1);
 inputdev_player(0,&p);inputdev_player(0,&p);sample(0,1,100,100,-1,0);assert(global_buttons==1);assert(!inputdev_player(0,&p)&&p.mouse_buttons==1);
 takes=1;generation++;touchpad_foreground_frame();int gx=global_x;sample(0,1,400,300,-1,0);assert(!global_buttons&&global_x==gx);assert(!inputdev_player(0,&p)&&!p.mouse_buttons);
 takes=0;generation++;touchpad_foreground_frame();sample(0,0,-1,0,-1,0);sample(0,1,100,100,-1,0);assert(!inputdev_player(0,&p)&&p.mouse_buttons==1);
 gamepad_touch_gone(0);inputdev_pad_gone(0);assert(!global_buttons);assert(!inputdev_player(0,&p)&&!p.devices&&!p.mouse_buttons);
 uint32_t second=inputdev_pad_bind(1,"bt:ds4",IDEV_BT,0x054c,0x09cc,"BT DS4");assert(second&&!inputdev_assign(second,3));inputdev_pad(1,0,axis,PAD_KIND_PS4,IDEV_BT);
 sample(1,0,-1,0,-1,0);sample(1,0,100,100,-1,0);sample(1,0,120,120,-1,0);assert(!inputdev_player(2,&p)&&p.flags==5&&p.mouse_x>0&&p.mouse_y>0);assert(!inputdev_player(0,&other)&&!other.devices);
 struct input_device identity;assert(!inputdev_get(second,&identity)&&identity.kind==IDEV_PAD&&identity.source==IDEV_BT&&identity.player==3);
 assert(identity.touch_speed==INPUT_TOUCH_DEFAULT);
 // Identical 16-unit swipes with 4ms samples; sensitivity applies to both paths.
 sample(1,0,-1,0,-1,0);assert(!inputdev_set_touch_speed(second,25));
 sample(1,0,100,100,-1,0);int slow0=global_x;sample(1,0,116,100,-1,0);int slow=global_x-slow0;
 sample(1,0,-1,0,-1,0);assert(!inputdev_set_touch_speed(second,150));
 sample(1,0,100,100,-1,0);int fast0=global_x;sample(1,0,116,100,-1,0);int fast=global_x-fast0;
 assert(slow==12&&fast==72);assert(!inputdev_player(2,&p)&&p.mouse_x>0);
 assert(!inputdev_set_touch_speed(second,50));sample(1,0,-1,0,-1,0);
 gamepad_touch_gone(1);inputdev_pad_gone(1);
 assert(inputdev_pad_bind(2,"bt:ds4",IDEV_BT,0x054c,0x09cc,"BT DS4")==second);
 assert(inputdev_pad_touch_speed(2)==50);
 inputdev_pad_mouse(-1,1,2,3,1,0);inputdev_pad_mouse(8,1,2,3,1,0);
 puts("DS4 production glue: assigned P2/P1 isolation, combined mouse/pad, delta/wheel, independent taps, legacy P1, policy release and unplug PASS");return 0;}
'''
with tempfile.TemporaryDirectory(prefix='ds4-player-') as td:
 p=Path(td);(p/'test.c').write_text(pre+source[start:end]+post);exe=p/('test.exe' if os.name=='nt' else 'test')
 cmd=[os.environ.get('CC','clang'),'-DHOST','-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(root/'src/kernel'),str(p/'test.c'),str(root/'src/kernel/touchpad.c'),str(root/'src/kernel/inputdev.c'),str(root/'src/kernel/legacy_input.c'),'-o',str(exe)]
 subprocess.run(cmd,check=True);subprocess.run([str(exe)],check=True)
