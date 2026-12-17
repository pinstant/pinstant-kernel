#!/usr/bin/env python3
"""The GPU-memory eviction call site: the real a_gpu_bo_create body from
abi.c with scripted allocation results. Agent D."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
s=(ROOT/'src/kernel/abi.c').read_text(encoding='utf-8',errors='surrogateescape').replace('\r\n','\n')
start=s.index('static int a_gpu_bo_create(');end=s.index('{',start)+1;depth=1
while depth:depth+=(s[end]=='{')-(s[end]=='}');end+=1
source=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define PIN_E_NOMEM -12
#define PIN_E_NOSPC -28
#define PROG_MAX_BOS 64
#define L_GRES 5
enum { SLOT_GAME,SLOT_SHELL,SLOT_SAVER };
struct pin_bo { int x; };
struct prog { int slot; char id[16]; };
static struct prog me={SLOT_GAME,"game"};
static struct prog *P(void){return &me;}
static int locked,fg=1,parked,evictions,tries,script[4],logs;
static uint64_t spin_lock_irqsave(int l){assert(l==L_GRES&&!locked);locked=1;return 7;}
static void spin_unlock_irqrestore(int l,uint64_t f){assert(l==L_GRES&&locked&&f==7);locked=0;}
static int smp_on_fg_core(void){return fg;}
static int loader_shell_evict(void){assert(!locked);if(!parked)return 0;parked=0;evictions++;return 1;}   // never under the GPU lock
static void st_log(const char *f,...){(void)f;logs++;}
static int raw_gpu_bo_create(uint64_t size,uint32_t flags,struct pin_bo *o){(void)size;(void)flags;(void)o;assert(locked);return script[tries++];}
'''+s[start:end]+r'''
static int run(int slot,int on_fg,int shell_parked,int r0,int r1){
    me.slot=slot;fg=on_fg;parked=shell_parked;evictions=tries=logs=0;script[0]=r0;script[1]=r1;
    struct pin_bo o;int r=a_gpu_bo_create(4096,0,&o);assert(!locked);return r;
}
int main(void){
    assert(run(SLOT_GAME,1,1,0,0)==0&&tries==1&&!evictions&&parked);                       // enough memory: the dashboard stays
    assert(run(SLOT_GAME,1,1,PIN_E_NOMEM,0)==0&&tries==2&&evictions==1&&!parked);           // short: unloaded, second try succeeds
    assert(run(SLOT_GAME,1,1,PIN_E_NOMEM,PIN_E_NOMEM)==PIN_E_NOMEM&&tries==2&&evictions==1);// still short: one retry only
    assert(run(SLOT_GAME,1,0,PIN_E_NOMEM,0)==PIN_E_NOMEM&&tries==1&&!evictions);            // nothing parked: fails as before
    assert(run(SLOT_GAME,0,1,PIN_E_NOMEM,0)==PIN_E_NOMEM&&tries==1&&!evictions&&parked);    // a worker's allocation never evicts
    assert(run(SLOT_SAVER,1,1,PIN_E_NOMEM,0)==PIN_E_NOMEM&&tries==1&&!evictions&&parked);   // only a game evicts
    assert(run(SLOT_SHELL,1,1,PIN_E_NOMEM,0)==PIN_E_NOMEM&&tries==1&&!evictions);
    assert(run(SLOT_GAME,1,1,PIN_E_NOSPC,0)==PIN_E_NOSPC&&tries==1&&!evictions&&logs==1);   // the handle limit is not a memory shortage
    puts("Eviction call site PASS: a game short of GPU memory on the foreground core unloads the parked dashboard once and retries; nothing else does");
}
'''
with tempfile.TemporaryDirectory(prefix='evict-site-') as tmp:
    p=Path(tmp)/'test.c';p.write_text(source,encoding='utf-8',errors='surrogateescape');exe=p.with_suffix('')
    subprocess.run(['cc','-std=gnu11','-O1','-g','-Wall','-Wextra','-Werror',str(p),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
