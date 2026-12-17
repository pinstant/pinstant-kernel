"""Compile the actual PCT1 ABI boundary and opt-in pump tail with kernel stubs."""
from pathlib import Path
import os, subprocess, tempfile, shlex
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/abi.c').read_text()
helper=s[s.index('static struct prog *live_overlay_owner;'):s.index('static void pump(struct prog *p)')]
start=s.index('    if (loader_overlay_active()) {\n        if(live_overlay_owner!=p && !loader_live_panel(p))appthreads_pause(p);')
end=s.index('    scrsave_frame(p);',start)
loop=s[start:end]
abi=s[s.index('_Static_assert(sizeof(struct pin_context_row)'):s.index('const struct pin_abi *abi_get_abi(uint32_t major',s.index('_Static_assert(sizeof(struct pin_context_row)'))]
if '// ------------------------------------------------------------- social (SOC1) ---' in abi: abi=abi[:abi.index('// ------------------------------------------------------------- social (SOC1) ---')]   # SOC1 follows PCT1: not this test's
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pin_context_tab.h"
#include "pin_abi.h"
#define USE_AUDIO 1
#define USE_REMOTE 1
#define USE_PADS 1
#define SLOT_GAME 0
struct prog {int slot,kill_req,suspend_req,susp_phase,quit_deadline,perms;};
static struct prog a={0,0,0,0,0,PIN_PERM_NET},b={1,0,0,0,0,0},*caller=&a;
static int live,open,close_after,close_calls,mute,pauses,resumes,taps,steps,heartbeat,foreground=1,owner_bytes,publishes,takes,clears;
static const void *owner_mem;
static struct prog *P(void){return caller;}
static int native_ui_foreground(struct prog*p){return foreground&&p==caller;}
static int prog_range_ok(struct prog*p,const void*m,uint64_t n){return p==caller&&m==owner_mem&&n<=(uint64_t)owner_bytes;}
static int loader_overlay_active(void){return open;}
static int game_live,neutral;
static int loader_live_panel(struct prog *p){return p==&a && game_live;}
#define legacy_input_neutral(r,k,p,f) ((void)(p),++neutral)
static void guest_panel_yield(struct prog *p){(void)p;}
static int safestop_due(struct prog *p){(void)p;return 0;}
#define st_log(...) ((void)0)
static int context_tab_live(struct prog*p){return live&&p==&a;}
static int context_tab_publish(struct prog*p,const struct pin_context_tab*q){assert(p==&a&&q!=owner_mem&&q->size==sizeof *q);publishes++;return 0;}
static int context_tab_take(struct prog*p,struct pin_context_event*q){assert(p==&a&&q!=owner_mem&&q->size==sizeof *q);takes++;q->id=5;q->value=1;return 1;}
static int context_tab_clear(struct prog*p){assert(p==&a);clears++;return 0;}
static void inputdev_clear_taps(void){taps++;}
static void audio_mute(int on){mute=on;}
/* the mini-dash's audio hook (audio_filter_ctl.c), reduced to its mute path: called where audio_mute was */
static void audio_overlay_pause(struct prog*p,int live_owner){(void)p;(void)live_owner;audio_mute(1);}
static void audio_overlay_resume(struct prog*p){(void)p;audio_mute(0);}
static void appthreads_pause(struct prog*p){assert(p==&a);pauses++;}
static void appthreads_resume(struct prog*p){assert(p==&a);resumes++;}
static void remote_foreground_poll(int k){(void)k;}
static void feed(void){}
static void sysui_overlay_frame(void){steps++;if(close_after&&steps>=close_after)open=0;}
static void view_foreground(void){}
static void bgsched_overlay_frame(void){}
static void sysboot_frame(void){}
static void storage_poll(void){}
static int netabi_pump(void){return -1;}
static void abi_event_push(struct prog*p,int t,int c,int v){(void)p;(void)t;(void)c;(void)v;}
static void wifi_kernel_frame(void){}
static void audio_pump(void){}
static int pad_cur;
struct pad_event{int x;};
static int gamepad_events(int*p,struct pad_event*e,int n){(void)p;(void)e;(void)n;return 0;}
static void prog_pause_point(struct prog*p){(void)p;heartbeat++;}
static void sysui_overlay_close(void){open=0;close_calls++;}
'''
post=r'''
int main(void){
    const struct pin_context_tab_api *api=&context_tab_api;
    struct pin_context_tab q={.size=sizeof q,.count=1,.flags=PIN_CONTEXT_TAB_F_LIVE};
    struct pin_context_event e={.size=sizeof e};
    owner_mem=&q;owner_bytes=sizeof q;
    assert(api->abi_major==PIN_CONTEXT_TAB_ABI&&api->size==sizeof *api);
    assert(api->publish(0)==PIN_E_INVAL&&publishes==0);
    assert(api->publish(&q)==0&&publishes==1);
    owner_bytes=sizeof q-1;assert(api->publish(&q)==PIN_E_INVAL);owner_bytes=sizeof q;
    caller=&b;assert(api->publish(&q)==PIN_E_ACCES&&api->clear()==PIN_E_ACCES&&api->is_open()==PIN_E_ACCES);caller=&a;
    foreground=0;assert(api->publish(&q)==PIN_E_ACCES);foreground=1;
    open=1;assert(api->is_open()==1&&api->publish(&q)==PIN_E_BUSY&&api->clear()==PIN_E_BUSY);
    owner_mem=&e;owner_bytes=sizeof e;assert(api->take(&e)==0&&takes==0&&e.id==0);
    live=1;owner_mem=&q;owner_bytes=sizeof q;assert(api->publish(&q)==0&&publishes==2);
    q.flags=0;assert(api->publish(&q)==PIN_E_BUSY);q.flags=PIN_CONTEXT_TAB_F_LIVE;
    open=0;owner_mem=&e;owner_bytes=sizeof e;assert(api->take(&e)==1&&e.id==5&&e.value==1);
    assert(api->clear()==0&&clears==1);assert(api->is_open()==0);
    /* Legacy apps block through all overlay frames, then resume/unmute once. */
    live=0;open=1;close_after=3;assert(!live_overlay_input_owned(&a));run_overlay(&a);
    assert(steps==3&&pauses==1&&resumes==1&&!mute&&!live_overlay_owner&&heartbeat==0);
    /* A live owner gets one iteration at each call, old app never does. */
    steps=0;close_after=0;live=1;open=1;assert(live_overlay_input_owned(&a)&&!live_overlay_input_owned(&b));run_overlay(&a);
    assert(steps==1&&pauses==2&&resumes==1&&mute&&live_overlay_owner==&a&&heartbeat==1);
    run_overlay(&a);assert(steps==2&&pauses==2&&resumes==1&&mute&&heartbeat==2);
    close_after=3;run_overlay(&a);assert(steps==3&&resumes==2&&!mute&&!live_overlay_owner&&taps==1);
    /* external close or teardown ends persistent mute; other owner does not. */
    open=1;close_after=0;run_overlay(&a);assert(mute&&live_overlay_owner==&a);
    live_overlay_end(&b);assert(mute);open=0;live_overlay_end(&a);assert(!mute&&!live_overlay_owner&&taps==2);
    open=1;a.quit_deadline=1;run_overlay(&a);assert(close_calls==1&&!open&&!mute&&!live_overlay_owner);
    /* A foreground game needs no context tab opt-in or worker pause. */
    live=0;game_live=1;open=1;steps=neutral=heartbeat=0;a.quit_deadline=0;
    int before=pauses;
    run_overlay(&a);run_overlay(&a);
    assert(open && live_overlay_input_owned(&a) && steps==2 && heartbeat==2 && neutral && pauses==before);
    a.susp_phase=1;run_overlay(&a);
    assert(!open && !mute && !live_overlay_owner);
    puts("PCT1 ABI bounds, owner/core gate, deferred event, normal/live pump, input/mute/lifecycle PASS");
}
'''
# Actual ABI pump checks the optional view hook for NULL; a stub function is always true.
pre=pre.replace('static void view_foreground(void){}','static void vf(void){}\nstatic void (*view_foreground)(void)=vf;')
with tempfile.TemporaryDirectory(prefix='pct1-') as td:
    p=Path(td);src=p/'test.c';src.write_text(pre+helper+'\nstatic void run_overlay(struct prog*p){\n'+loop+'}\n'+abi+post)
    exe=p/('test.exe' if os.name=='nt' else 'test')
    cmd=[os.environ.get('CC','clang'),'-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.getenv('SANITIZE','')),'-I'+str(root/'src/kernel'),str(src),'-o',str(exe)]
    subprocess.run(cmd,check=True);subprocess.run([str(exe)],check=True)
