#!/usr/bin/env python3
"""The resident shell: the real loader bodies (prog_park, loader_run_prog,
the loader_shell_* functions and loader_shell_session) with real context
switches (ucontext) and a scripted shell and games. Agent D."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
def body(signature):
    s=(ROOT/'src/kernel/loader.c').read_text().replace('\r\n','\n');start=s.index(signature);end=s.index('{',start)+1;depth=1
    while depth:depth+=(s[end]=='{')-(s[end]=='}');end+=1
    return s[start:end]
source=r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
enum { PROG_FREE,PROG_RUNNING,PROG_SUSPENDED,PROG_EXITED,PROG_HUNG,PROG_PARKED };
enum { SLOT_GAME,SLOT_SHELL,SLOT_SAVER,SLOT_COUNT };
#define LOADER_PARKED -10
#define LOADER_SUSPENDED -11
#define LOADER_HUNG -12
#define PIN_SUSPEND_NONE 0
#define PIN_E_ACCES -13
#define PIN_GAMES "games"
#define PIN_SAVES "saves"
enum { PIN_LAUNCH_NORMAL,PIN_LAUNCH_APP_EXITED,PIN_LAUNCH_APP_CRASHED,PIN_LAUNCH_RECOVERY,PIN_LAUNCH_APP_SUSPENDED };
struct ctx { ucontext_t u; };
struct boot { uint32_t launch_reason; int last_exit_code; const char *last_app_id; };
struct prog { int kill_req,state,slot,persisted,exit_code,susp_mode,susp_ram;struct ctx ctx,*ret;char id[72],last_app[72];struct boot boot; };
static struct prog progs[SLOT_COUNT],*cur;
static struct { const char *dir,*save,*entry; uint64_t perms; } sys_shell;
static struct { int pending; char id[72]; char args[128]; int resume; } req;
static const char *launch_args;
static unsigned starts,teardowns,released,pointer_gone,hops;
static unsigned spin_fg_core=1;
#define liverun_to_front(p) (&(p)->ctx)
static void smp_fg_hop(unsigned c){spin_fg_core=c;hops++;}
static int live_allowed;static void liverun_allow(int on){live_allowed=on;}
static void ctx_switch(struct ctx *save,const struct ctx *load){swapcontext(&save->u,(ucontext_t *)&load->u);}
static void appthreads_pause(struct prog *v){(void)v;}
static void appthreads_resume(struct prog *v){(void)v;}
static void appthreads_stop(struct prog *v){(void)v;}
static void st_log(const char *fmt,...){(void)fmt;}
static void st_mkdir_p(const char *d){(void)d;}
static uint64_t st_ms(void){return 0;}
static void safestop_game_frozen(struct prog *v,int failed){(void)v;(void)failed;}
static void safestop_game_exited(struct prog *v){(void)v;}
static void watch_pause_point(struct prog *v){(void)v;}
static void watch_enter(struct prog *v){assert(v==cur);}
static void watch_leave(struct prog *v){(void)v;}
static int watch_handle_hung(struct prog *v){(void)v;return 0;}
static const struct ctx *watch_resume_ctx(void){return 0;}
static void scrsave_shell_gone(void){}
static void vinput_owner_gone(struct prog *v){(void)v;}
static void osk_ov_gone_(struct prog *v){(void)v;}
static void (*const osk_ov_owner_gone)(struct prog *)=osk_ov_gone_;   // weak in the kernel
static void artcache_game_quit(const char *key,int owned_){(void)key;(void)owned_;}
static void pointer_owner_gone(struct prog *v){(void)v;pointer_gone++;}
static int suspend_persist(struct prog *v){(void)v;return 0;}
static void abi_display_save_and_release(struct prog *v){(void)v;released++;}
static void abi_display_park(struct prog *v){(void)v;released++;}
static void abi_display_unpark(struct prog *v){(void)v;}
static int abi_display_owned(const struct prog *v){(void)v;return 1;}
static void liveview_capture(const char *key,int owns){(void)key;(void)owns;}
static void guest_hide(struct prog *v){(void)v;}
static const char *suspend_key(struct prog *v){return v->id;}
static void suspend_delete(const char *key){(void)key;}
static void abi_teardown(struct prog *v){(void)v;teardowns++;}
static int games_find(const char *id){(void)id;return 0;}
static void games_internal(int i,void *a,const char **entry,int *t,uint64_t *pm){(void)i;(void)a;(void)entry;(void)t;(void)pm;}
static int fail(char *err,size_t es,int rc,const char *m){snprintf(err,es,"%s",m);return rc;}
static const char *suspended;                         // the game held in memory, if any
static const char *loader_suspended_id(void){return suspended;}
// what the next game does: >=0 exits with it, LOADER_SUSPENDED is put away, <0 crashes
static int game_result;
static int evict_next;
int loader_shell_parked(void);
int loader_shell_evict(void);
static char launched[8][72];static unsigned n_launched;
static int games_launch(const char *id){
    assert(progs[SLOT_SHELL].state==PROG_PARKED||progs[SLOT_SHELL].state==PROG_FREE);   // never while the shell runs
    snprintf(launched[n_launched++],72,"%s",id);
    suspended=game_result==LOADER_SUSPENDED?"g":0;return game_result;
}
static int loader_resume(void){snprintf(launched[n_launched++],72,"resume");suspended=game_result==LOADER_SUSPENDED?"g":0;return game_result;}
void prog_park(struct prog *p);
int loader_run_prog(struct prog *p);
int loader_shell_stay(struct prog *p,int on);
int loader_shell_stays(const struct prog *p);
int loader_shell_parked(void);
int loader_shell_park(struct prog *p);
int loader_shell_evict(void);
// ---- the shell program and the kernel side of its calls (abi.c's shell_handover) ----
static void prog_exit(struct prog *p,int code){p->exit_code=code;p->state=PROG_EXITED;ctx_switch(&p->ctx,p->ret);abort();}
static int app_launch(const char *id,int resume){
    struct prog *p=cur;assert(p==&progs[SLOT_SHELL]);
    req.pending=1;req.resume=resume;snprintf(req.id,sizeof req.id,"%s",id?id:"");
    if(!loader_shell_stays(p))prog_exit(p,0);
    return loader_shell_park(p);
}
static unsigned step;
static void shell_main(void){
    struct prog *p=&progs[SLOT_SHELL];
    if(starts==1){
        assert(p->boot.launch_reason==PIN_LAUNCH_NORMAL);
        assert(!live_allowed);assert(!loader_shell_stays(p));assert(!loader_shell_stay(p,1));assert(loader_shell_stays(p));assert(live_allowed);                // the setting: games keep running
        assert(loader_shell_stay(&progs[SLOT_GAME],1)==PIN_E_ACCES);
        game_result=3;step=1;                          // a game that exits with 3
        assert(app_launch("g1",0)==1);                 // ... and we are still here, same program
        assert(starts==1&&cur==p&&p->state==PROG_RUNNING&&spin_fg_core==3);
        assert(p->boot.launch_reason==PIN_LAUNCH_APP_EXITED&&p->boot.last_exit_code==3&&!strcmp(p->boot.last_app_id,"g1"));
        game_result=LOADER_SUSPENDED;step=2;           // a game put away (Home)
        assert(app_launch("g2",0)==1);
        assert(p->boot.launch_reason==PIN_LAUNCH_APP_SUSPENDED&&!strcmp(p->boot.last_app_id,"g2"));
        game_result=-5;step=3;                         // resumed, then it crashes
        assert(app_launch(0,1)==1);
        assert(p->boot.launch_reason==PIN_LAUNCH_APP_CRASHED&&p->boot.last_exit_code==-5&&!strcmp(p->boot.last_app_id,"g"));
        assert(released==3&&pointer_gone==3&&starts==1&&!teardowns);
        game_result=0;step=4;evict_next=1;             // memory is short while this one runs: the kernel unloads us
        app_launch("g3",0);
        assert(!"an evicted shell does not come back");
    }
    if(starts==2){                                     // started afresh, as a shell always was
        assert(p->boot.launch_reason==PIN_LAUNCH_APP_EXITED&&!strcmp(p->boot.last_app_id,"g3"));
        assert(!loader_shell_stays(p));                // a new program asks again
        assert(live_allowed);                          // the user's setting outlives the eviction
        game_result=1;step=5;
        app_launch("g4",0);                            // without staying: unloaded as before
        assert(!"a shell that does not stay is unloaded by its launch");
    }
    assert(starts==3&&p->boot.launch_reason==PIN_LAUNCH_APP_EXITED&&p->boot.last_exit_code==1);
    assert(!loader_shell_stay(p,1));assert(!loader_shell_stay(p,0));assert(!loader_shell_stays(p));
    prog_exit(p,5);
}
static char stacks[4][256*1024];
static int start(int slot,const char *id,const char *gdir,const char *sdir,const char *entry,char *err,size_t es,
                 const char *args,uint32_t reason,int last_exit,const char *last_app){
    (void)gdir;(void)sdir;(void)entry;(void)err;(void)es;(void)args;
    struct prog *p=&progs[slot];assert(p->state==PROG_FREE||p->state==PROG_EXITED);
    memset(p,0,sizeof *p);p->slot=slot;snprintf(p->id,sizeof p->id,"%s",id);
    p->boot.launch_reason=reason;p->boot.last_exit_code=last_exit;
    if(last_app&&last_app[0]){snprintf(p->last_app,sizeof p->last_app,"%s",last_app);p->boot.last_app_id=p->last_app;}
    getcontext(&p->ctx.u);p->ctx.u.uc_stack.ss_sp=stacks[starts%4];p->ctx.u.uc_stack.ss_size=sizeof stacks[0];p->ctx.u.uc_link=0;
    makecontext(&p->ctx.u,shell_main,0);
    starts++;
    return 0;
}
'''
# the eviction hook: the scripted game 3 "runs out of memory" while the shell is parked
source=source.replace('snprintf(launched[n_launched++],72,"%s",id);','snprintf(launched[n_launched++],72,"%s",id);\n    if(evict_next){evict_next=0;assert(loader_shell_parked());assert(loader_shell_evict()==1);assert(!loader_shell_parked()&&!loader_shell_evict());}')
for s in ('void prog_park(','int loader_run_prog(','int loader_shell_stay(','int loader_shell_stays(','int loader_shell_parked(','int loader_shell_park(','int loader_shell_evict(','int loader_shell_session('):
    if s=='int loader_shell_stay(': source+='\nstatic struct prog *stay_shell;'
    source+='\n'+body(s)
source+=r'''
int main(void){
    char err[64]="";
    assert(loader_shell_session("shell",err,sizeof err)==5);
    assert(starts==3&&teardowns>=2);
    const char *want[]={"g1","g2","resume","g3","g4"};
    assert(n_launched==5);for(unsigned i=0;i<5;i++)assert(!strcmp(launched[i],want[i]));
    assert(spin_fg_core==1&&cur==0&&step==5);
    puts("Resident shell PASS: stays through exit, put-away, resume and crash with the boot block updated; evicted and started afresh; unloaded as before when it does not ask");
}
'''
with tempfile.TemporaryDirectory(prefix='resident-shell-') as tmp:
    p=Path(tmp)/'test.c';p.write_text(source);exe=p.with_suffix('')
    subprocess.run(['cc','-std=gnu11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-Wno-unused-but-set-variable',str(p),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
