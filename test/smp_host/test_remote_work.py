"""Compile production remote foreground bridge with deterministic device stubs."""
import os, subprocess, tempfile
from pathlib import Path
root=Path(__file__).resolve().parents[2]
src=(root/'src/net/remote.c').read_text()
start=src.index('static struct remote_fg_job *fg_allocate(int kind)')
end=src.index('static int parse_head(',start)
bridge=src[start:end]
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include "spin.h"
#include "fgwork.h"
#define USE_BOOTIMG 1
#define REMOTE_FG_MAX 36
#define REMOTE_FG_TIMEOUT_MS 2000
#define DBG_PAIR_SLOT 1
enum { C_FREE,C_FGWAIT,C_BODY,C_SEND };
enum { B_NONE,B_DISCARD,P_NONE,P_SHOT };
enum {FG_KEY,FG_DEBUG_NAV,FG_PAD,FG_MOUSE,FG_POINTER,FG_RELEASE,FG_LAUNCH,FG_OS_PREPARE,FG_OS_CONFIRM,FG_INSTALL,FG_VIEW,FG_PAIR_NOTICE,FG_SHOT,FG_ACCOUNT_START,FG_ACCOUNT_FINISH};
struct rconn {void *pcb; struct {int n;} rx; uint8_t *shot_own; const uint8_t *shot; unsigned shot_w,shot_h,shot_pitch,shot_scale,shot_x,shot_y; uint64_t prod_left; int state,dead,os_deploy,olen,ooff,prod,after,body_kind,keepalive,got,clen; uint32_t os_lost,os_generation;char obuf[128],after_arg[64],fpath[128];};
struct remote_fg_job {struct fgwork work;struct rconn *client,*copy;int kind;uint32_t start,epoch;char text[128];char account_key[65];};
static struct remote_fg_job *fg_job[REMOTE_FG_MAX];
static uint32_t input_epoch,tm;static int calls,prepared,opened,migrating,viewed;
static uint32_t now_ms(void){return tm;}
static void success(struct rconn*c){c->olen=3;memcpy(c->obuf,"OK!",3);calls++;}
static void view_account_wipe(void*p,size_t n){memset(p,0,n);}
static void account_read_key(char key[65]){assert(spin_host_core==1);strcpy(key,"test-private-key");}
static void h_account_ready(struct rconn*c,int finish,const char key[65]){assert(spin_host_core==0);assert(!strcmp(key,"test-private-key"));assert(finish==0||finish==1);success(c);c->state=C_SEND;}
static void h_key(struct rconn*c,int p){(void)p;success(c);}
#define HANDLER(n) static void n(struct rconn*c){success(c);}
static int block_shot,entered_shot;
static void h_shot(struct rconn*c){
 c->shot_own=malloc(16);assert(c->shot_own);memset(c->shot_own,0x5a,16);
 c->shot=c->shot_own;c->shot_w=c->shot_h=2;c->shot_pitch=8;c->shot_scale=1;c->prod_left=12;c->prod=P_SHOT;
 __atomic_store_n(&entered_shot,1,__ATOMIC_RELEASE);
 while(__atomic_load_n(&block_shot,__ATOMIC_ACQUIRE))sched_yield();
 success(c);
}
HANDLER(h_mouse) HANDLER(h_pointer) HANDLER(h_release) HANDLER(h_launch) HANDLER(h_os_confirm) HANDLER(h_debug_navigate)
static void sysboot_os_replaced(const char*s){(void)s;prepared++;}
static void sysboot_img_plain_deploy(void){}
static int games_install_inbox_async(void){calls++;return 0;}
static void dbg_log(const char*s){(void)s;}
static void view_msg(const char*s,uint32_t n){(void)s;(void)n;viewed++;}
static void dbg_pin(int n,const char*s){(void)n;(void)s;}
static void dbg_alert(void){}
static uint32_t sysdrive_write_lost(void){return 7;}
static uint32_t sysdrive_generation(void){return 9;}
static int migration_busy(void){return migrating;}
static int put_begin(struct rconn*c,const char*p){(void)c;(void)p;opened++;return 0;}
static void reply_err(struct rconn*c,int code,const char*s){(void)s;c->state=C_SEND;c->olen=code;}
static void fg_execute(struct fgwork*,void*);
'''
tests=r'''
static void drain(void){spin_host_core=1;smp_drain(&fg_calls,SMP_RING_SLOTS);spin_host_core=0;}
static void *thread_drain(void *p){(void)p;drain();return 0;}
static int jobs(void){int n=0;for(int i=0;i<REMOTE_FG_MAX;i++)n+=!!fg_job[i];return n;}
int main(void){
 spin_host_core=0;spin_go_live();struct rconn c={.keepalive=1};
 assert(!fg_submit(&c,FG_KEY)&&c.state==C_FGWAIT);drain();fg_reap();
 assert(c.state==C_SEND&&c.olen==3&&!memcmp(c.obuf,"OK!",3)&&calls==1&&!jobs());
 for(int kind=FG_ACCOUNT_START;kind<=FG_ACCOUNT_FINISH;kind++) {
  memset(&c,0,sizeof c);assert(!fg_submit(&c,kind));drain();fg_reap();assert(c.state==C_SEND&&c.olen==3&&!jobs());
 }
 calls=1;
 memset(&c,0,sizeof c);assert(!fg_submit(&c,FG_KEY));fg_detach(&c);
 c.state=C_BODY;drain();fg_reap();assert(c.state==C_BODY&&calls==1&&!jobs());
 assert(!fg_submit(&c,FG_KEY));tm+=2000;fg_reap();
 assert(c.state==C_SEND&&c.olen==503&&jobs()==1&&calls==1);
 c.state=C_BODY;drain();fg_reap();assert(c.state==C_BODY&&!jobs()&&calls==1);
 c.os_deploy=2;assert(!fg_submit(&c,FG_OS_PREPARE));assert(!opened);
 drain();assert(prepared==1&&!opened);fg_reap();
 assert(opened==1&&c.state==C_BODY&&c.os_deploy==2&&c.os_lost==7&&c.os_generation==9);
 assert(!fg_submit(&c,FG_OS_PREPARE));drain();migrating=1;fg_reap();
 assert(c.state==C_SEND&&c.olen==503&&opened==1);migrating=0;
 assert(!fg_message(FG_VIEW,"k1",2));input_epoch++;drain();fg_reap();assert(!viewed);
 assert(!fg_message(FG_VIEW,"k1",2));drain();fg_reap();assert(viewed==1);
 // Queue saturation must reject without leaking job allocations.
 for(int i=0;i<SMP_RING_SLOTS;i++)assert(!fg_message(FG_VIEW,"x",1));
 assert(fg_message(FG_VIEW,"x",1)<0);drain();fg_reap();assert(!jobs());
 // A private snapshot transfers ownership only after foreground completion.
 memset(&c,0,sizeof c);assert(!fg_submit(&c,FG_SHOT));drain();fg_reap();
 assert(c.prod==P_SHOT&&c.prod_left==12&&c.shot==c.shot_own&&c.shot_w==2&&c.shot_pitch==8&&c.shot[15]==0x5a&&!jobs());
 free(c.shot_own);c.shot_own=0;
 // Disconnect after allocation but before reaping cannot leak or update reuse.
 assert(!fg_submit(&c,FG_SHOT));drain();fg_detach(&c);c.state=C_BODY;fg_reap();assert(c.state==C_BODY&&!jobs());
 // Timeout during capture: the detached request stays alive until retirement.
 memset(&c,0,sizeof c);entered_shot=0;block_shot=1;assert(!fg_submit(&c,FG_SHOT));
 pthread_t th;assert(!pthread_create(&th,0,thread_drain,0));
 while(!__atomic_load_n(&entered_shot,__ATOMIC_ACQUIRE))sched_yield();
 tm+=2000;fg_reap();assert(c.state==C_SEND&&c.olen==503&&jobs()==1);
 __atomic_store_n(&block_shot,0,__ATOMIC_RELEASE);pthread_join(th,0);fg_reap();
 assert(!jobs()&&c.olen==503&&!c.shot_own);
 assert(!spin_violations);
 puts("production remote bridge: reply, timeout, disconnect/reuse, deferred OS body, migration race, input epoch and queue saturation passed");
}
'''
with tempfile.TemporaryDirectory(prefix='remote-work-') as temp:
    c=Path(temp)/'remote.c';exe=Path(temp)/'remote'
    c.write_text(preamble+bridge+tests)
    subprocess.run([os.environ.get('CC','cc'),'-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-DHOST','-DSPIN_CHECK','-I'+str(root/'src/kernel'),str(c),str(root/'src/kernel/fgwork.c'),str(root/'src/kernel/smpcall.c'),str(root/'src/kernel/spin.c'),'-pthread','-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
