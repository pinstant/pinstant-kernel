"""Compile actual loader lifecycle bodies with instrumented context boundaries."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
def body(signature):
    s=(ROOT/'src/kernel/loader.c').read_text();start=s.index(signature);end=s.index('{',start)+1;depth=1
    while depth:depth+=(s[end]=='{')-(s[end]=='}');end+=1
    return s[start:end]
source=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
enum { PROG_FREE,PROG_RUNNING,PROG_SUSPENDED,PROG_EXITED,PROG_HUNG,PROG_PARKED };
enum { SLOT_GAME,SLOT_SHELL,SLOT_SAVER };
#define LOADER_PARKED -10
#define LOADER_SUSPENDED -11
#define LOADER_HUNG -12
#define PIN_SUSPEND_NONE 0
struct ctx { int unused; };
struct prog { int state,slot,persisted,exit_code,susp_mode,susp_ram;struct ctx ctx,*ret;char id[8]; };
static struct prog p,shell,*cur;
static unsigned paused,resumed,stopped,teardowns,mode,next_state,watched;
static int tls;
static void *main_tls=&tls;
static void appthreads_pause(struct prog *v){assert(v==&p && v->state==PROG_RUNNING);paused++;}
static void appthreads_resume(struct prog *v){assert(v==cur && v->state==PROG_RUNNING && main_tls==&tls);resumed++;}
static void appthreads_stop(struct prog *v){assert(v==&p && cur==v);stopped++;main_tls=NULL;}
static void st_log(const char *fmt,...){(void)fmt;}
static void safestop_game_frozen(struct prog *v,int failed){(void)v;(void)failed;}
static void safestop_game_exited(struct prog *v){(void)v;}
static void watch_pause_point(struct prog *v){assert(v==cur && resumed);watched++;}
static void watch_enter(struct prog *v){assert(v==cur);}
static void watch_leave(struct prog *v){assert(v==&p);}
static int watch_handle_hung(struct prog *v){(void)v;return 0;}
static const struct ctx *watch_resume_ctx(void){return &p.ctx;}
static void ctx_switch(struct ctx *save,const struct ctx *load){
    if(!mode){assert(save==&p.ctx && load==p.ret && p.state==PROG_PARKED && paused && !stopped);cur=&shell;}
    else {assert(load==&p.ctx && save==p.ret && cur==&p);p.state=next_state;}
}
static void scrsave_shell_gone(void){}
static void vinput_owner_gone(struct prog *v){(void)v;}
static void pointer_owner_gone(struct prog *v){(void)v;}
static unsigned captures,persists,released;
static int owned=1;
static int suspend_persist(struct prog *v){(void)v;assert(captures==persists+1 && !released);persists++;return 0;} // the last picture is taken first
static void abi_display_save_and_release(struct prog *v){(void)v;assert(captures==1);released++;} // ... and before its planes leave the screen
static int abi_display_owned(const struct prog *v){assert(v==&p);return owned;}
static void liveview_capture(const char *key,int owns){assert(!strcmp(key,"test") && owns==owned && !released);captures++;}
static void guest_hide(struct prog *v){(void)v;}
static const char *suspend_key(struct prog *v){(void)v;return "test";}
static void suspend_delete(const char *key){(void)key;}
static void abi_teardown(struct prog *v){assert(v==&p && stopped);teardowns++;}
'''
source+='\n'+body('void prog_park(')+'\n'+body('int loader_run_prog(')
source+=r'''
int main(void){
    struct ctx parent;p.state=PROG_RUNNING;p.slot=SLOT_SAVER;p.ret=&parent;cur=&p;
    prog_park(&p);assert(paused==1 && resumed==1 && watched==1 && !stopped && main_tls==&tls);
    mode=1;next_state=PROG_PARKED;cur=&shell;
    assert(loader_run_prog(&p)==LOADER_PARKED && cur==&shell && !stopped && main_tls==&tls && !teardowns);
    next_state=PROG_EXITED;p.exit_code=7;
    assert(loader_run_prog(&p)==7 && stopped==1 && !main_tls && teardowns==1 && p.state==PROG_FREE);
    assert(!captures); // savers, shells and exits keep no last picture
    // Agent D: a game that freezes has its last picture kept before the snapshot and before its planes go.
    p.slot=SLOT_GAME;p.susp_mode=1;next_state=PROG_SUSPENDED;
    assert(loader_run_prog(&p)==LOADER_SUSPENDED && captures==1 && persists==1 && released==1);
    puts("Loader parking PASS: workers pause/resume, TLS survives shell slices, exit retires before teardown, a freezing game's last picture is kept first");
}
'''
with tempfile.TemporaryDirectory(prefix='loader-park-') as tmp:
    p=Path(tmp)/'test.c';p.write_text(source);exe=p.with_suffix('')
    subprocess.run(['cc','-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',str(p),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
