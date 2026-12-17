#!/usr/bin/env python3
"""A card snapshot resumed while a resident shell is parked: the shell's GPU
buffers can sit where the game's must come back. loader_run (the real body)
then unloads the parked shell and restores once more, instead of deleting the
snapshot and starting the game afresh. Agent D, found on the Pi 400."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
def body(signature):
    s=(ROOT/'src/kernel/loader.c').read_text().replace('\r\n','\n');start=s.index(signature);end=s.index('{',start)+1;depth=1
    while depth:depth+=(s[end]=='{')-(s[end]=='}');end+=1
    return s[start:end]
source=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
enum { PROG_FREE,PROG_RUNNING,PROG_SUSPENDED };
enum { SLOT_GAME,SLOT_SHELL,SLOT_COUNT };
#define SUSPEND_E_GPU_IN_USE (-5)
#define PIN_LAUNCH_NORMAL 0
struct prog { int state,persisted; char id[72]; };
struct loader_engine_req { const char *game_id; };
static struct prog progs[SLOT_COUNT];
static const struct loader_engine_req *engine_req;
static const char *launch_args;
static int parked,evicted,restores,deleted,fresh,ran,gpu_busy_until_evicted,damaged;
static int loader_abi_supported(int m){return m==1;}
static const char *suspend_key(struct prog *p){return p->id;}
static int liverun_is(struct prog *p){(void)p;return 0;}
static void launch_cover_resume(struct prog *p,const char *k){(void)p;(void)k;}
static void launch_cover_begin(struct prog *p,const char *k){(void)p;(void)k;}
static void launch_cover_abort(struct prog *p){(void)p;}
static int loader_run_prog(struct prog *p){(void)p;ran++;return 0;}
static int fail(char *e,size_t n,int rc,const char *m){snprintf(e,n,"%s",m);return rc;}
static void loader_kill_suspended(void){}
static int suspend_exists(const char *k){(void)k;return 1;}
static void st_log(const char *f,...){(void)f;}
static void suspend_delete(const char *k){(void)k;deleted++;}
static int start(int slot,const char *id,const char *g,const char *s,const char *e,char *err,size_t es,const char *a,int r,int l,const char *la)
{(void)slot;(void)id;(void)g;(void)s;(void)e;(void)err;(void)es;(void)a;(void)r;(void)l;(void)la;fresh++;return 0;}
static int loader_shell_evict(void){if(!parked)return 0;parked=0;evicted++;return 1;}
static int suspend_restore(struct prog *p,const char *k,char *err,size_t es)
{
    (void)k;restores++;
    if(damaged){snprintf(err,es,"snapshot damaged");return -2;}
    if(gpu_busy_until_evicted&&parked){snprintf(err,es,"GPU memory in use");return SUSPEND_E_GPU_IN_USE;}
    if(gpu_busy_until_evicted==2){snprintf(err,es,"GPU memory in use");return SUSPEND_E_GPU_IN_USE;}
    p->state=PROG_SUSPENDED;return 0;
}
static void reset(void){memset(progs,0,sizeof progs);parked=evicted=restores=deleted=fresh=ran=gpu_busy_until_evicted=damaged=0;}
'''
source+='\n'+body('int loader_run(')
source+=r'''
int main(void){
    char err[96];
    // 1. the parked shell holds the game's GPU range: unloaded, restored, the snapshot kept
    reset();parked=1;gpu_busy_until_evicted=1;
    assert(loader_run("g","d","s","game.elf",1,err,sizeof err)==0);
    assert(restores==2&&evicted==1&&!deleted&&!fresh&&ran==1);
    // 2. nothing parked and the range is taken: as before (snapshot removed, fresh start)
    reset();gpu_busy_until_evicted=2;
    assert(loader_run("g","d","s","game.elf",1,err,sizeof err)==0);
    assert(restores==1&&!evicted&&deleted==1&&fresh==1);
    // 3. parked, but the snapshot is damaged: the shell stays, as before
    reset();parked=1;damaged=1;
    assert(loader_run("g","d","s","game.elf",1,err,sizeof err)==0);
    assert(restores==1&&!evicted&&parked&&deleted==1&&fresh==1);
    // 4. parked and the range is free: the shell stays
    reset();parked=1;
    assert(loader_run("g","d","s","game.elf",1,err,sizeof err)==0);
    assert(restores==1&&!evicted&&parked&&!deleted&&!fresh);
    puts("Restore with a parked shell PASS: unloaded only when its GPU memory is in the way; snapshot kept");
}
'''
with tempfile.TemporaryDirectory(prefix='restore-evict-') as tmp:
    p=Path(tmp)/'test.c';p.write_text(source);exe=p.with_suffix('')
    subprocess.run(['cc','-std=gnu11','-O1','-g','-Wall','-Wextra','-Werror','-Wno-unused-function','-Wno-unused-variable','-Wno-unused-parameter',str(p),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
