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
#define SLOT_MICRO 3
#define PROG_RUNNING 1
static struct { uint64_t job; uint32_t alive; } smp_cpu[4];
static void one(void){} static void two(void){}
struct prog { int slot,state; }; static struct prog p,*cur=&p;
static unsigned context; static int front,overlay;
static unsigned appthreads_context(void){return context;}
static int loader_front(void *unused){(void)unused;return front;}
static int loader_overlay_active(void){return overlay;}
static int loader_live_panel(const struct prog *p){(void)p;return 0;}
#define PIN_THREADS_ABI 0x50544831u
static int table;
static const void *appthreads_table(uint32_t size){return size<=120 ? &table : NULL;}
#define PIN_SOCIAL_ABI 0x534F4331u                        // SOC1: not this test's
static const void *social_abi_table(uint32_t size){(void)size;return NULL;}
#define PIN_GUIDE_ABI 0x314F4447u                         // GDO1: not this test's
static const void *guide_abi_table(uint32_t size){(void)size;return NULL;}
#define PIN_OSK_ABI 0x314B534Fu                           // OSK1: not this test's
static const void *osk_abi_table(uint32_t size){(void)size;return NULL;}
#define PIN_HINTS_ABI 0x31544E48u                         // HNT1: not this test's
static const void *inputhint_abi_table(uint32_t size){(void)size;return NULL;}
#define PIN_DYNRES_ABI 0x31524450u                        // PDR1: not this test's
static const void *abi_get_abi(uint32_t major,uint32_t size){(void)major;(void)size;return NULL;}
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
    p.slot=SLOT_MICRO;front=SLOT_MICRO;assert(appthreads_foreground()==cur);   // a microapp in front has workers too
    p.slot=4;front=4;assert(!appthreads_foreground());                       // a background microapp (bgsched) does not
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
static int smp_on_fg_core(void){return smp_core_id()==1;}
static void chore_fg_beat(void){}
static uint64_t chore_fg_beat_ms(void){return 0;}
static int chore_fg_alive(uint64_t a,uint64_t b){(void)a;(void)b;return fg_alive;}
static unsigned beats,writes,last_ticks,inject_beat,inject_write,late_override,armed;
static uint64_t now,reset_at; static jmp_buf reset;
static uint64_t read_cntfrq(void){return 65536000;}
static uint64_t read_cntpct(void){
    now+=1000;
    if(late_override && last_ticks==1){late_override=0;reset_at=now+200000;}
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
// Run the real restart path against the watchdog model above, including
// the period after unmount when no foreground heartbeat can be assumed.
static int stop_prepared,marked,flushed;
static void (*perfboot_before_restart)(void);
static void pi_stop_prepare(void){stop_prepared=1;}
static void dbg_log(const char *s){(void)s;}
#define KLOG_F_REBOOT 1
static void klog_mark(unsigned f,uint64_t t){(void)t;assert(f==KLOG_F_REBOOT && stop_prepared);marked++;}
static void console_flush(int ms){assert(ms==1000 && marked);flushed++;}
'''
watch+='\n'+body('src/kernel/kernel.c','void pi_reboot(void)')
watch+=r'''
static void check_reboot(unsigned cpu,unsigned alive,unsigned late){
    core=cpu;fg_alive=alive;late_override=late;stop_prepared=marked=flushed=0;
    if(!setjmp(reset)){pi_reboot();assert(0);}
    assert(stop_prepared && marked==1 && flushed==1);
    assert(watchdog_emergency && last_ticks==1 && !beats);
    assert(writes>=2+late);
    // Another core can still try a normal feed after shutdown has committed.
    if(!setjmp(reset)){pi_watchdog_arm(15<<16);assert(0);}
    assert(last_ticks==1 && !beats);
}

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
    fresh();check_reboot(0,0,0);   // remote restart, stale foreground
    fresh();check_reboot(1,1,1);   // safe stop, normal write already in flight
    puts("Restart PASS: stale foreground, in-flight write and later feed");
    puts("Terminal reset PASS: normal feeds cannot undo emergency; in-flight feed reasserted");
}
'''
with tempfile.TemporaryDirectory(prefix='thread-kernel-edges-') as tmp:
    for name,source in [('core',mail),('watchdog',watch)]:
        path=Path(tmp)/(name+'.c');path.write_text(source);exe=path.with_suffix('')
        subprocess.run(shlex.split(os.environ.get('CC','cc'))+['-std=c11','-O1','-g','-Wall','-Wextra','-Werror','-fsanitize=address,undefined','-pthread',str(path),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
