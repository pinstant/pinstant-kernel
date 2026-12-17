#!/usr/bin/env python3
"""Production mailbox/platform/watchdog bodies with scripted host peers."""
from pathlib import Path
import os
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[2]
def body(path,signature):
    source=(ROOT/path).read_text();start=source.index(signature);brace=source.index('{',start)
    depth=1;end=brace+1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}');end+=1
    return (source[start:end].replace('__asm__ volatile("sev" ::: "memory");','(void)0;').replace('__asm__ volatile("yield" ::: "memory");','host_relax();')
        .replace('__asm__ volatile("mrs %0, fpcr; mrs %1, fpsr" : "=r"(n->fpcr), "=r"(n->fpsr));','n->fpcr=n->fpsr=0;'))
common='#define _GNU_SOURCE\n#include <assert.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n#include <pthread.h>\n#include <setjmp.h>\n'
mail=common+r'''
#define SMP_CORES 4
#define USE_APP_THREADS 1
#define USE_FG_CORE3 0
#define USE_SMP 2
#define SLOT_GAME 1
#define SLOT_SHELL 0
#define SLOT_SAVER 2
#define SLOT_MICRO 3
#define PIN_THREAD_MAX_WORKERS 16u
#define APPTHREADS_CONTEXTS 24u
#define PROG_RUNNING 1
#define PIN_E_BUSY -16
static uint32_t spin_live=1,core_id=1;
static struct {uint64_t job;uint32_t alive;}smp_cpu[4];
static uint32_t smp_core_id(void){return core_id;}
static uint32_t spin_fg_core=1;
struct prog{uint64_t base,size,image_size,heap_base,heap_size;int slot,state;};
static struct prog program,*cur=&program;
static int front=SLOT_GAME,overlay;
static int loader_front(void*p){(void)p;return front;}
static int loader_overlay_active(void){return overlay;}
static int live_panel;
static int loader_live_panel(const struct prog *p){return p==cur && live_panel;}
struct ctx{uint64_t x[12],sp;};
static struct native_worker{struct ctx app;struct prog*owner;uint32_t ready,finished,blocked,claimed;uint64_t wait_start,wait_timeout,last_run;uint64_t fpcr,fpsr;}native_workers[APPTHREADS_CONTEXTS];
static struct scheduler_core{struct ctx kernel;unsigned started,current;uint64_t entered;}schedulers[2];
static void run_one(void){}static void run_two(void){}static void appthreads_trampoline(void){}
static uint64_t read_cntpct(void){static uint64_t t;return ++t;}
static void boot_motion_yield_core(unsigned c){(void)c;}
static int live;static int liverun_is(const struct prog*p){(void)p;return live;}
int smp_run_on(uint32_t core, void (*fn)(void));
static int appthreads_core3_loop(void){if(!schedulers[1].started){if(smp_run_on(3,run_two))return -1;schedulers[1].started=1;}return 0;}
static uint32_t asked;   // what appthreads.c would hold: 0 = no request yet
uint32_t appthreads_default_cores(const struct prog *p);
static uint32_t appthreads_worker_cores(const struct prog *p){return asked?asked:appthreads_default_cores(p);}
static uint32_t (*const keep_cores_)(const struct prog *)=appthreads_worker_cores;
'''
mail+='\n'+body('src/kernel/smp.c','int smp_run_on(')
for signature in ('int appthreads_available(', 'unsigned appthreads_context(', 'struct prog *appthreads_foreground(', 'static struct prog *calling_program(', 'int appthreads_range(', 'uint32_t appthreads_default_cores(', 'int appthreads_launch('):
    mail+='\n'+body('src/kernel/appthreads_platform.c',signature)
mail+=r'''
static pthread_barrier_t start,end;
static int result[2];
static void*submit(void*arg){
    unsigned index=(unsigned)(uintptr_t)arg;
    for(unsigned i=0;i<20000;i++){
        pthread_barrier_wait(&start);
        result[index]=smp_run_on(3,index?run_two:run_one);
        pthread_barrier_wait(&end);
    }
    return 0;
}
int main(void){
    (void)keep_cores_;
    smp_cpu[2].alive=smp_cpu[3].alive=1;
    assert(appthreads_available());assert(!smp_run_on(2,run_one));
    assert(smp_run_on(2,run_two)==-1&&smp_cpu[2].job==(uintptr_t)run_one);
    assert(smp_run_on(3,0)==-1&&smp_run_on(0,run_one)==-1&&smp_run_on(4,run_one)==-1);
    program.slot=SLOT_GAME;program.state=PROG_RUNNING;
    assert(appthreads_foreground()==cur);overlay=1;assert(!appthreads_foreground());
    live_panel=1;assert(appthreads_foreground()==cur && calling_program()==cur);
    live_panel=0;overlay=0;
    front=0;assert(!appthreads_foreground());front=SLOT_GAME;
    program.state=0;assert(!appthreads_foreground());program.state=PROG_RUNNING;
    // Launch: core 2's scheduler starts with the first worker of any program,
    // core 3's (the spill core) too while the foreground thread is not there.
    smp_cpu[2].job=0;smp_cpu[3].job=(uintptr_t)run_one;      // core 3 busy with a boot job
    assert(!appthreads_launch(1,cur,(void*)0x100000,65536));
    assert(smp_cpu[2].job==(uintptr_t)run_one&&schedulers[0].started&&!schedulers[1].started);
    assert(native_workers[0].owner==cur&&native_workers[0].ready&&!native_workers[0].claimed);
    assert(native_workers[0].app.sp==0x110000&&native_workers[0].app.x[0]==1);
    smp_cpu[3].job=0;
    static struct prog shell;shell.slot=SLOT_SHELL;shell.state=PROG_RUNNING;
    assert(!appthreads_launch(2,&shell,(void*)0x100000,65536));       // another program's worker
    assert(native_workers[1].owner==&shell&&schedulers[1].started&&smp_cpu[3].job==(uintptr_t)run_two);
    assert(appthreads_default_cores(&shell)==1&&appthreads_default_cores(&program)==1);   // core 2 for all; core 3 when asked
    // Core 2 busy with something else before any worker ran: refused, nothing published.
    memset(native_workers,0,sizeof native_workers);schedulers[0].started=0;smp_cpu[2].job=(uintptr_t)run_two;
    assert(appthreads_launch(3,cur,(void*)0x100000,65536)==PIN_E_BUSY&&!native_workers[2].ready&&!native_workers[2].owner);
    smp_cpu[2].job=0;
    // The main context's program: the one in front, or a game under the dashboard (live-run).
    front=SLOT_SHELL;assert(!appthreads_foreground()&&!calling_program());
    live=1;assert(calling_program()==cur);live=0;front=SLOT_GAME;
    memset(native_workers,0,sizeof native_workers);
    assert(!appthreads_launch(2,cur,(void*)0x100000,65536));       // the checks below use context 2 on core 3
    schedulers[1].current=2;
    program.base=0x100000;program.size=0x200000;program.image_size=0x1000;
    program.heap_base=0x110000;program.heap_size=0x10000;
    assert(appthreads_range((void*)0x110000,65536,2));
    assert(!appthreads_range((void*)0x110000,65537,2));
    assert(!appthreads_range((void*)0x100001,4,1));
    assert(!appthreads_range((void*)0x100000,UINT64_MAX,0));
    core_id=3;cur=0;assert(appthreads_range((void*)0x110000,32,2));
    native_workers[1].owner=0;assert(!appthreads_range((void*)0x110000,32,2));core_id=1;cur=&program;
    schedulers[1].current=0;
    pthread_barrier_init(&start,0,3);pthread_barrier_init(&end,0,3);pthread_t peers[2];
    pthread_create(peers,0,submit,(void*)0);pthread_create(peers+1,0,submit,(void*)1);
    for(unsigned i=0;i<20000;i++){
        __atomic_store_n(&smp_cpu[3].job,0,__ATOMIC_RELEASE);
        pthread_barrier_wait(&start);pthread_barrier_wait(&end);
        assert((result[0]==0)+(result[1]==0)==1);
        assert(smp_cpu[3].job==(uintptr_t)(result[0]==0?run_one:run_two));
    }
    pthread_join(peers[0],0);pthread_join(peers[1],0);
    puts("production mailbox/platform PASS: 20000 concurrent claims, scheduler start (core 2, spill core 3, busy), live-run main, foreground/range/stack checks");
}
'''
watch=common+r'''
#define PM_WDOG 1
#define PM_RSTC 2
#define PM_PASSWORD 0x5a000000u
#define PM_RSTC_WRCFG_CLR 0xffffffcfu
#define PM_RSTC_WRCFG_FULL_RESET 0x20u
static uint32_t watchdog_emergency,spin_live=1,core_id;
static unsigned beat,fgbeat,alive_calls,alive=1,writes,last_ticks,inject_beat,inject_write,late_override;
static uint64_t now,reset_at;static int armed;
static jmp_buf reset;
static uint32_t smp_core_id(void){return core_id;}
static int smp_on_fg_core(void){return smp_core_id()==1;}
static uint64_t read_cntfrq(void){return 65536000;}
static uint64_t read_cntpct(void){
    now+=1000;
    if(late_override){late_override=0;reset_at=now+200000;}
    if(armed&&now>=reset_at)longjmp(reset,1);
    return now;
}
static uint64_t chore_fg_beat_ms(void){return 0;}
static int chore_fg_alive(uint64_t n,uint64_t b){(void)n;(void)b;alive_calls++;return alive;}
static void watch_beat(void){beat++;if(inject_beat)watchdog_emergency=1;}
static void chore_fg_beat(void){fgbeat++;}
static uint32_t mmio_read(unsigned reg){(void)reg;return 0;}
static void mmio_write(unsigned reg,unsigned value){
    if(reg==PM_WDOG){writes++;last_ticks=value&0xfffff;reset_at=now+(uint64_t)last_ticks*1000;
        if(inject_write&&last_ticks>1){inject_write=0;watchdog_emergency=1;}}
    if(reg==PM_RSTC)armed=1;
}
static void host_relax(void){}
'''
for signature in ('static void watchdog_arm_raw(', 'void pi_watchdog_emergency(', 'void pi_watchdog_arm('):
    watch+='\n'+body('src/kernel/kernel.c',signature)
watch+=r'''
static void fresh(void){watchdog_emergency=0;beat=fgbeat=alive_calls=writes=last_ticks=inject_beat=inject_write=late_override=0;alive=1;now=reset_at=0;armed=0;core_id=0;}
int main(void){
    fresh();pi_watchdog_arm(15<<16);assert(last_ticks==(15<<16)&&alive_calls==1);
    fresh();alive=0;pi_watchdog_arm(15<<16);assert(!writes);
    fresh();alive=0;
    if(!setjmp(reset)){pi_watchdog_emergency();assert(0);}
    assert(last_ticks==1&&!beat&&!fgbeat&&!alive_calls&&watchdog_emergency);
    fresh();alive=0;watchdog_emergency=1;
    if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1&&!beat&&!fgbeat&&!alive_calls);
    fresh();core_id=1;inject_beat=1;
    if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1&&beat==1);
    fresh();inject_write=1;
    if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1&&writes==2);
    fresh();late_override=1;
    if(!setjmp(reset)){pi_watchdog_emergency();assert(0);}
    assert(last_ticks==1&&writes>=2&&now>=65536);
    puts("production watchdog PASS: staleFG bypass, no callbacks, latched feeds, in-flight races, bounded reassert");
}
'''
with tempfile.TemporaryDirectory(prefix='appthread-platform-') as temporary:
    for name,source in [('mailbox',mail),('watchdog',watch)]:
        path=Path(temporary)/f'{name}.c';path.write_text(source);binary=path.with_suffix('')
        subprocess.run([os.environ.get('CC','cc'),'-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-pthread',str(path),'-o',str(binary)],check=True)
        subprocess.run([str(binary)],check=True)
