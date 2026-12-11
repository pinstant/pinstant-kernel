/* Frozen old libpin client + real registry/router/media filter. GPL-2.0-or-later. */
#include <pinstant/pin.h>
#include "legacy_input.h"
#include "gamepad.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static struct legacy_input route;
static uint8_t keys[32];
static struct pin_event queue[512];static int qn;
static uint32_t tm;static int media_active,commands,moves,buttons_seen;
const struct pin_abi *__pin_abi;
void pin_yield(void){}
static void emit(void *ctx,int type,int device,int code,int value,int value2){
 (void)ctx;assert(qn<512);queue[qn++]=(struct pin_event){.type=type,.device=device,.code=code,.value=value,.value2=value2};
 if(type==PIN_EV_MOUSE_MOVE)moves+=value;
 if(type==PIN_EV_MOUSE_BUTTON&&value)buttons_seen++;
}
static void filtered(void *ctx,const struct pm_event *e){
 legacy_input_pad_emitted(&route,e);
 int type=e->type==PADEV_BUTTON?PIN_EV_PAD_BUTTON:e->type==PADEV_AXIS?PIN_EV_PAD_AXIS:e->type==PADEV_ADDED?PIN_EV_DEVICE_ADDED:PIN_EV_DEVICE_REMOVED;
 emit(ctx,type,e->slot+1,e->code,e->value,0);
}
static void command(void *ctx,uint32_t cmd,int step){(void)ctx;(void)cmd;(void)step;commands++;}
static void pad(void *ctx,const struct pm_event *e){struct padmedia_io io={filtered,command,ctx};padmedia_input(&io,e,tm,media_active);}
static void tick(void){legacy_input_sample(&route,keys,0,emit,pad);struct padmedia_io io={filtered,command,0};padmedia_tick(&io,tm,media_active);}
static int poll(struct pin_event *out,uint32_t max){if(!qn)tick();int n=qn<(int)max?qn:(int)max;memcpy(out,queue,n*sizeof*out);memmove(queue,queue+n,(qn-n)*sizeof*out);qn-=n;return n;}
static int get_pad(uint32_t p,struct pin_pad_state *out){if(p>=8||!out)return PIN_E_INVAL;memset(out,0,sizeof*out);out->buttons=route.buttons[p];out->kind=route.kind[p];out->source=route.source[p];memcpy(out->axis,route.axis[p],sizeof out->axis);return 0;}
static int get_player(uint32_t p,struct pin_player_state *out){struct input_player_state s;int r=inputdev_player(p,&s);if(!r){legacy_input_visible(&route,p,&s,media_active);memcpy(out,&s,sizeof s);}return r;}
static void update(void){tm+=16;pin_input_update();}
int main(void){
 struct pin_abi api={.size=sizeof api,.event_poll=poll,.input_pad=get_pad,.input_player=get_player};__pin_abi=&api;
 int16_t a[6]={0};
 uint32_t xbox=inputdev_pad_bind(0,"real:xbox",IDEV_USB,1,2,"Xbox");
 uint32_t ds4=inputdev_pad_bind(1,"real:ds4",IDEV_BT,3,4,"DS4");
 assert(inputdev_pad_player(0)==1&&inputdev_pad_player(1)==2);assert(!inputdev_assign(ds4,1));
 inputdev_pad(0,1,a,PAD_KIND_XBOX360,IDEV_USB);inputdev_pad(1,1,a,PAD_KIND_PS4,IDEV_BT);update();
 assert(pin_pad_connected(0)&&pin_pad_down(0,PIN_PAD_A)&&pin_pad_pressed(0,PIN_PAD_A));assert(!pin_pad_connected(1));
 inputdev_pad(0,0,a,PAD_KIND_XBOX360,IDEV_USB);update();assert(pin_pad_down(0,PIN_PAD_A)&&!pin_pad_released(0,PIN_PAD_A));
 inputdev_pad(1,0,a,PAD_KIND_PS4,IDEV_BT);update();assert(!pin_pad_down(0,PIN_PAD_A)&&pin_pad_released(0,PIN_PAD_A));
 // Fixel's statically compiled slot0 helpers see either controller.
 inputdev_pad(1,1,a,PAD_KIND_PS4,IDEV_BT);a[0]=-20000;inputdev_pad(0,0,a,PAD_KIND_XBOX360,IDEV_USB);update();
 assert(pin_pad_pressed(0,PIN_PAD_A)&&pin_pad_axis(0,0)==-20000);
 struct pin_pad_state state;assert(!pin_pad_get(0,&state)&&state.buttons==1&&state.axis[0]==-20000);
 // Same-player duplicate keyboard and mouse routes; P4 devices do not leak.
 uint32_t k1=inputdev_connect("keyboard:1",IDEV_KEYBOARD,IDEV_USB,0,0,0,"K1",1);
 uint32_t k2=inputdev_connect("keyboard:2",IDEV_KEYBOARD,IDEV_USB,1,0,0,"K2",1);
 uint8_t kb[32]={0};kb[0]=1u<<4;inputdev_keys(k1,kb);inputdev_keys(k2,kb);update();assert(pin_key_pressed(4));
 memset(kb,0,32);inputdev_keys(k1,kb);update();assert(pin_key_down(4)&&!pin_key_released(4));
 assert(!inputdev_assign(k2,4));update();assert(!pin_key_down(4)&&pin_key_released(4));
 uint32_t m1=inputdev_connect("mouse:1",IDEV_MOUSE,IDEV_USB,0,0,0,"M1",1);
 uint32_t m4=inputdev_connect("mouse:4",IDEV_MOUSE,IDEV_USB,1,0,0,"M4",4);
 update();inputdev_mouse(m1,12,0,0,1);inputdev_mouse(m4,100,0,0,1);update();assert(moves==12&&buttons_seen==1);
 // Brief press+release survives both old events and the independent raw API.
 memset(a,0,sizeof a);inputdev_pad(0,0,a,PAD_KIND_XBOX360,IDEV_USB);inputdev_pad(1,0,a,PAD_KIND_PS4,IDEV_BT);update();
 inputdev_pad(1,1,a,PAD_KIND_PS4,IDEV_BT);inputdev_pad(1,0,a,PAD_KIND_PS4,IDEV_BT);update();assert(pin_pad_pressed(0,PIN_PAD_A));update();assert(pin_pad_released(0,PIN_PAD_A));
 // Logical move/disconnect: no physical slot1 input leaks to old player2.
 inputdev_pad(1,1,a,PAD_KIND_PS4,IDEV_BT);update();assert(!inputdev_assign(ds4,4));update();assert(!pin_pad_down(0,PIN_PAD_A)&&pin_pad_connected(3)&&!pin_pad_down(3,PIN_PAD_A));
 inputdev_pad(1,0,a,PAD_KIND_PS4,IDEV_BT);update();inputdev_pad(1,1,a,PAD_KIND_PS4,IDEV_BT);update();assert(pin_pad_pressed(3,PIN_PAD_A));
 inputdev_pad_gone(1);update();assert(!pin_pad_connected(3)&&!pin_pad_axis(3,0));
 // Overlay/PSS restored old static arrays: removal clears axes/connection.
 a[0]=24000;inputdev_pad(0,1,a,PAD_KIND_XBOX360,IDEV_USB);update();assert(pin_pad_axis(0,0)==24000);
 inputdev_clear_taps();emit(0,PIN_EV_PAUSED,0,0,0,0);legacy_input_neutral(&route,keys,0,emit);padmedia_reset();emit(0,PIN_EV_RESUMED,0,0,0,0);update();
 assert(pin_pad_axis(0,0)==0&&!pin_pad_down(0,PIN_PAD_A)&&!pin_key_down(4));
 update();assert(pin_pad_connected(0)&&!pin_pad_pressed(0,PIN_PAD_A));
 // Reserved simultaneous media chord never appears in old events or snapshots.
 memset(a,0,sizeof a);inputdev_pad(0,0,a,PAD_KIND_XBOX360,IDEV_USB);update();media_active=1;padmedia_reset();
 inputdev_pad(0,(1u<<PIN_PAD_START)|(1u<<PIN_PAD_BACK)|(1u<<PIN_PAD_RB)|(1u<<PIN_PAD_GUIDE),a,PAD_KIND_XBOX360,IDEV_USB);update();
 assert(commands==1&&!pin_pad_down(0,PIN_PAD_RB)&&!pin_pad_pressed(0,PIN_PAD_RB)&&!pin_pad_down(0,PIN_PAD_GUIDE));
 assert(!pin_pad_get(0,&state)&&!(state.buttons&((1u<<PIN_PAD_START)|(1u<<PIN_PAD_BACK)|(1u<<PIN_PAD_RB))));
 // A departed player cannot receive an expired deferred Start press.
 inputdev_pad(0,0,a,PAD_KIND_XBOX360,IDEV_USB);update();inputdev_pad(0,1u<<PIN_PAD_START,a,PAD_KIND_XBOX360,IDEV_USB);update();inputdev_pad_gone(0);update();tm+=200;update();assert(!pin_pad_connected(0)&&!pin_pad_down(0,PIN_PAD_START));
 // Virtual slots don't shift a new real controller's default; saved assignment wins.
 inputdev_pad_bind(0,"virtual:new",IDEV_VIRTUAL,0,0,"Remote");
 uint32_t real=inputdev_pad_bind(2,"real:fresh",IDEV_USB,5,6,"Real");assert(inputdev_pad_player(2)==1);
 assert(!inputdev_assign(real,8));inputdev_pad_gone(2);assert(inputdev_pad_bind(3,"real:fresh",IDEV_USB,5,6,"Real")==real&&inputdev_pad_player(3)==8);
 struct input_device id;assert(!inputdev_get(xbox,&id)&&id.player==1);assert(!inputdev_get(real,&id)&&id.player==8);
 puts("precompiled legacy client: same-P1 Xbox/DS4 OR edges+axes, keys/mouse isolation, taps, sparse remap/disconnect, PSS neutralization, media reservations and virtual defaults passed");
}
