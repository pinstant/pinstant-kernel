"""Compile production core-claim, foreground and terminal-reset bodies on host."""
from pathlib import Path
import os, subprocess, tempfile, shlex
ROOT=Path(__file__).resolve().parents[2]
def body(path, signature):
    s=(ROOT/path).read_text(); start=s.index(signature); end=s.index('{',start)+1; depth=1
    while depth:
        depth+=(s[end]=='{')-(s[end]=='}');end+=1
    return s[start:end].replace('__asm__ volatile("sev" ::: "memory");','(void)0;').replace('__asm__ volatile("yield" ::: "memory");','(void)0;')
headers='#define _GNU_SOURCE\n#include <assert.h>\n#include <stdint.h>\n#include <pthread.h>\n#include <setjmp.h>\n#include <stdio.h>\n'
mail=headers+r'''
#define SMP_CORES 4
#define SLOT_GAME 0
#define SLOT_SHELL 1
#define SLOT_SAVER 2
#define PROG_RUNNING 1
static struct { uint64_t job; uint32_t alive; } smp_cpu[4];
static void one(void){} static void two(void){}
struct prog { int slot,state; }; static struct prog p,*cur=&p;
static unsigned context; static int front,overlay;
static unsigned appthreads_context(void){return context;}
static int loader_front(void *unused){(void)unused;return front;}
static int loader_overlay_active(void){return overlay;}
#define PIN_THREADS_ABI 0x50544831u
static int table;
static const void *appthreads_table(uint32_t size){return size<=120 ? &table : NULL;}
'''
mail+=body('src/kernel/smp.c','int smp_run_on(')+'\n'
mail+=body('src/kernel/appthreads_platform.c','struct prog *appthreads_foreground(')
guest=body('src/kernel/guest.c','const void *guest_get_abi(')
mail+='\n'+guest[:guest.index('    if (major != 1')]+ '    return NULL;\n}\n'
mail+=r'''
static pthread_barrier_t start,end; static int result[2];
static void *submit(void *arg) {
    unsigned index=(unsigned)(uintptr_t)arg;
    for(unsigned i=0;i<20000;i++) {
        pthread_barrier_wait(&start);result[index]=smp_run_on(3,index?two:one);
        pthread_barrier_wait(&end);
    }
    return NULL;
}
int main(void) {
    smp_cpu[3].alive=1;
    assert(smp_run_on(3,NULL)==-1 && smp_run_on(0,one)==-1 && smp_run_on(4,one)==-1);
    p.state=PROG_RUNNING;
    assert(appthreads_foreground()==cur);
    overlay=1;assert(!appthreads_foreground());overlay=0;
    front=-1;assert(!appthreads_foreground());front=0;
    p.state=0;assert(!appthreads_foreground());p.state=PROG_RUNNING;
    context=1;assert(!appthreads_foreground());context=0;
    p.slot=SLOT_SAVER;front=SLOT_SAVER;assert(appthreads_foreground()==cur);
    assert(guest_get_abi(PIN_THREADS_ABI,120)==&table);
    assert(!guest_get_abi(PIN_THREADS_ABI,121));
    overlay=1;assert(!guest_get_abi(PIN_THREADS_ABI,120));overlay=0;
    front=SLOT_SHELL;assert(!guest_get_abi(PIN_THREADS_ABI,120));front=SLOT_SAVER;
    p.slot=SLOT_SHELL;assert(!appthreads_foreground());
    front=SLOT_SHELL;assert(appthreads_foreground()==cur);
    p.slot=3;front=3;assert(!appthreads_foreground());
    assert(!guest_get_abi(PIN_THREADS_ABI,120));
    p.slot=SLOT_GAME;front=SLOT_GAME;
    pthread_barrier_init(&start,NULL,3);pthread_barrier_init(&end,NULL,3);
    pthread_t threads[2];
    pthread_create(&threads[0],NULL,submit,(void*)0);pthread_create(&threads[1],NULL,submit,(void*)1);
    for(unsigned i=0;i<20000;i++) {
        __atomic_store_n(&smp_cpu[3].job,0,__ATOMIC_RELEASE);
        pthread_barrier_wait(&start);pthread_barrier_wait(&end);
        assert((result[0]==0)+(result[1]==0)==1);
        assert(smp_cpu[3].job==(uintptr_t)(result[0]==0?one:two));
    }
    pthread_join(threads[0],NULL);pthread_join(threads[1],NULL);
    puts("Core/foreground PASS: 20000 racing claims; paused/hidden callers refused");
}
'''
watch=headers+r'''
#define PM_WDOG 1
#define PM_RSTC 2
#define PM_PASSWORD 0x5a000000u
#define PM_RSTC_WRCFG_CLR 0xffffffcfu
#define PM_RSTC_WRCFG_FULL_RESET 0x20u
static uint32_t watchdog_emergency;
static unsigned spin_live,core=1,fg_alive=1;
static unsigned smp_core_id(void){return core;}
static void chore_fg_beat(void){}
static uint64_t chore_fg_beat_ms(void){return 0;}
static int chore_fg_alive(uint64_t a,uint64_t b){(void)a;(void)b;return fg_alive;}
static unsigned beats,writes,last_ticks,inject_beat,inject_write,late_override,armed;
static uint64_t now,reset_at; static jmp_buf reset;
static uint64_t read_cntfrq(void){return 65536000;}
static uint64_t read_cntpct(void){
    now+=1000;
    if(late_override){late_override=0;reset_at=now+200000;}
    if(armed && now>=reset_at)longjmp(reset,1);
    return now;
}
static void watch_beat(void){beats++;if(inject_beat)watchdog_emergency=1;}
static uint32_t mmio_read(unsigned reg){(void)reg;return 0;}
static void mmio_write(unsigned reg,unsigned value){
    if(reg==PM_WDOG){writes++;last_ticks=value&0xfffff;reset_at=now+(uint64_t)last_ticks*1000;
        if(inject_write && last_ticks>1){inject_write=0;watchdog_emergency=1;}}
    if(reg==PM_RSTC)armed=1;
}
'''
for signature in ('static void watchdog_arm_raw(', 'void pi_watchdog_emergency(', 'void pi_watchdog_arm('):
    watch+='\n'+body('src/kernel/kernel.c',signature)
watch+=r'''
static void fresh(void){watchdog_emergency=beats=writes=last_ticks=inject_beat=inject_write=late_override=armed=0;now=reset_at=0;}
int main(void){
    fresh();pi_watchdog_arm(15<<16);assert(beats==1 && last_ticks==(15<<16));
    fresh();spin_live=1;core=0;fg_alive=0;pi_watchdog_arm(15<<16);assert(!beats && !writes);
    fresh();core=1;fg_alive=1;pi_watchdog_arm(15<<16);assert(beats==1);
    fresh();if(!setjmp(reset)){pi_watchdog_emergency();assert(0);}
    assert(last_ticks==1 && !beats && watchdog_emergency);
    fresh();watchdog_emergency=1;if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1 && !beats);
    fresh();inject_beat=1;if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1 && beats==1);
    fresh();inject_write=1;if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1 && writes==2);
    fresh();late_override=1;if(!setjmp(reset)){pi_watchdog_emergency();assert(0);}
    assert(last_ticks==1 && writes>=2);
    puts("Terminal reset PASS: normal feeds cannot undo emergency; in-flight feed reasserted");
}
'''
with tempfile.TemporaryDirectory(prefix='thread-kernel-edges-') as tmp:
    for name,source in [('core',mail),('watchdog',watch)]:
        path=Path(tmp)/(name+'.c');path.write_text(source);exe=path.with_suffix('')
        subprocess.run(shlex.split(os.environ.get('CC','cc'))+['-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-pthread',str(path),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
