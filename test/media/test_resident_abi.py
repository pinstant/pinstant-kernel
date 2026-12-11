"""Compile production restricted table, resident registration, stack guard and media ABI."""
from pathlib import Path
import subprocess,tempfile,os,shlex
r=Path(__file__).resolve().parents[2]
bg=(r/'src/kernel/bgsched.c').read_text();abi=(r/'src/kernel/abi.c').read_text();guest=(r/'src/kernel/guest.c').read_text()
def section(s,a,b):return s[s.index(a):s.index(b,s.index(a))]
stack=section(bg,'int bgsched_stack_range_ok(', 'static void bg_yield(')
lookup=section(bg,'static struct bgapp *bg_of(', '// Only the currently')
register=section(bg,'static int bg_micro_background(', 'static int bg_toast(')
table=section(bg,'static void table_build(', 'const void *bgsched_get_abi(')
guest_table=section(guest,'const void *guest_get_abi(', 'int guest_micro_running(')
wrappers=section(abi,'static int media_trusted(', '// At p\'s pause points')
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include "bgsched.h"
#include "media.h"
enum {PROG_RUNNING=1,PH_EMPTY=0,PH_INIT,PH_READY,PH_DEAD,BG_N=2,TICK_STACK=128*1024,OUT_REGISTERED=3};
struct prog {uint64_t base,size;int state,slot,app_type;char id[72];};
struct bgapp {int phase;struct prog *p;int (*tick)(uint32_t);uint8_t *stack;int parked_main;unsigned init_us;};
static struct {struct bgapp app[BG_N];struct bgapp *running;int sched;} B;
static struct prog *cur;
static struct prog *P(void){return cur;}
static uint64_t read_cntpct(void){return 1000;}
static uint64_t read_cntfrq(void){return 1000000;}
static struct {struct pin_abi t;void *ext[ABI_EXT_N];} full_table,bg_table,gtab;
static int gtab_ready;
static long g_denied(void){return PIN_E_ACCES;}
static long g_nosys(void){return PIN_E_NOSYS;}
static int g_theme(void){return 0;}
static int guest_abi_micro_badge(void){return 0;}
static int guest_abi_micro_notify_at(void){return 0;}
static int g_toast(void){return 0;}
static int g_req_quit(void){return 0;}
static int g_req_suspend(void){return 0;}
static int pointer_abi_show(void){return 0;}
static int pointer_abi_set_pos(void){return 0;}
static int pointer_abi_get(void){return 0;}
static int pointer_abi_config(void){return 0;}
static const struct pin_abi *abi_get_table(unsigned major,unsigned size){assert(major==1 && size==sizeof(struct pin_abi));return &full_table.t;}
static long denied(void){return PIN_E_ACCES;}
static long bg_denied_(void){return PIN_E_ACCES;}
static void bg_yield(void){}
static void bg_sleep(uint64_t t){(void)t;}
static int bg_event_poll(struct pin_event *p,uint32_t n){(void)p;(void)n;return 0;}
static int bg_theme(void *p){(void)p;return 0;}
static int bg_badge(uint32_t n,const char *s){(void)n;(void)s;return 0;}
static int bg_notify_at(uint64_t n,const char *s){(void)n;(void)s;return 0;}
static int bg_toast(const void *p){(void)p;return 0;}
static int bg_request_quit(void){return 0;}
static int vinput_abi_create(void){return 0;}
static int vinput_abi_push(void){return 0;}
static int vinput_abi_release(void){return 0;}
static int vinput_abi_destroy(void){return 0;}
static void irq_off(void){}
#define st_log(...) ((void)0)
static jmp_buf registered;
static int out_why;
static void ctx_switch(void *a,void *b){(void)a;(void)b;longjmp(registered,1);}
'''
post=r'''
static int tick(uint32_t n){return (int)n;}
static unsigned char stack_mem[TICK_STACK],foreign_stack[TICK_STACK],app_mem[8192],ui_mem[8192];
int main(void){
 // Every slot has a distinct sentinel: relative/absolute confusion cannot hide.
 void **src=(void **)((char *)&full_table+16);
 for(unsigned i=0;i<151;i++)src[i]=(void *)(uintptr_t)(0x10000+16*i);
 full_table.t.abi_major=1;full_table.t.size=sizeof full_table;
 table_build();
 for(unsigned i=0;i<3;i++)assert(bg_table.ext[EXT_UDP_QUEUE0+i]==src[120+i]);
 for(unsigned i=0;i<14;i++)assert(bg_table.ext[EXT_AUDIO0+i]==src[127+i]);
 for(unsigned i=0;i<5;i++)assert(bg_table.ext[EXT_MEDIA0+i]==src[141+i]);
 assert(bg_table.ext[EXT_GROUP]==src[149]);
 for(unsigned i=EXT_VDEC0;i<EXT_VDEC0+4;i++)assert(bg_table.ext[i]==(void *)denied);
 for(unsigned i=EXT_MIGRATE0;i<EXT_GROUP;i++)assert(bg_table.ext[i]==(void *)denied);
 assert(bg_table.ext[EXT_PLAYER]==(void *)denied);
 // Exercise the actual modal table and its media command, not a direct call
 // that would miss absolute-vs-tail-index mistakes on the browser side.
 src[144]=(void *)a_media_command;
 assert(guest_get_abi(1,sizeof gtab)==&gtab);
 for(unsigned i=0;i<5;i++)assert(gtab.ext[EXT_MEDIA0+i]==src[141+i]);
 assert(gtab.ext[EXT_GROUP]==src[149] && gtab.ext[EXT_PLAYER]==src[150]);
 for(unsigned i=EXT_MIGRATE0;i<EXT_GROUP;i++)assert(gtab.ext[i]==(void *)g_denied);
 assert(!guest_get_abi(2,sizeof gtab));
 int (*guest_send)(uint32_t,int64_t,const void *,uint32_t)=gtab.ext[EXT_MEDIA0+3];
 struct prog resident={.base=(uintptr_t)app_mem,.size=sizeof app_mem,.state=PROG_RUNNING,.slot=4};
 struct prog other={.base=(uintptr_t)ui_mem,.size=sizeof ui_mem,.state=PROG_RUNNING,.slot=3};
 memcpy(resident.id,"test.player",12);memcpy(other.id,resident.id,sizeof other.id);
 cur=&resident;B.app[0]=(struct bgapp){.phase=PH_INIT,.p=&resident,.stack=stack_mem};
 assert(!bgsched_stack_range_ok(&resident,stack_mem,1));
 // Production registration must pin the inbox before publishing PH_READY.
 if(!setjmp(registered)) {bg_micro_background(tick);assert(0);}
 assert(B.app[0].phase==PH_READY && out_why==OUT_REGISTERED);
 B.running=&B.app[0];
 assert(bgsched_stack_range_ok(&resident,stack_mem,TICK_STACK));
 assert(bgsched_stack_range_ok(&resident,stack_mem+TICK_STACK-1,1));
 assert(!bgsched_stack_range_ok(&resident,stack_mem+TICK_STACK-1,2));
 assert(!bgsched_stack_range_ok(&resident,(void *)((uintptr_t)stack_mem-1),1));
 assert(!bgsched_stack_range_ok(&resident,stack_mem,UINT64_MAX));
 assert(!bgsched_stack_range_ok(&resident,foreign_stack,1));
 assert(!bgsched_stack_range_ok(&other,stack_mem,1));
 assert(!bgsched_stack_range_ok(0,stack_mem,1));
 assert(!bgsched_stack_range_ok(&resident,0,1));
 assert(!prog_range_ok(&resident,stack_mem,1)); // unrelated ABI not broadened
 cur=&other;assert(!bgsched_stack_range_ok(&resident,stack_mem,1));cur=&resident;
 resident.state=0;assert(!bgsched_stack_range_ok(&resident,stack_mem,1));resident.state=PROG_RUNNING;
 B.app[0].phase=PH_DEAD;assert(!bgsched_stack_range_ok(&resident,stack_mem,1));B.app[0].phase=PH_READY;
 B.running=0;assert(!bgsched_stack_range_ok(&resident,stack_mem,1));B.running=&B.app[0];
 // A delayed browser can submit after many unrelated inbox readers.
 struct pin_media_cmd *cmd=(void *)stack_mem;
 unsigned char *data=stack_mem+4096;
 for(int i=0;i<20;i++){char id[32];snprintf(id,sizeof id,"other.%d",i);assert(media_take(id,cmd,0,0)==0);}
 cur=&other;memcpy(ui_mem,"queue",6);
 assert(guest_send(PIN_MEDIA_CMD_CUSTOM,0,ui_mem,6)==0);
 assert(a_media_command(PIN_MEDIA_CMD_CUSTOM,0,stack_mem,6)==PIN_E_INVAL);
 cur=&resident;
 assert(a_media_command_take((void *)foreign_stack,data,32)==PIN_E_INVAL);
 assert(a_media_command_take(cmd,foreign_stack,32)==PIN_E_INVAL);
 assert(a_media_command_take(cmd,data,32)==1 && cmd->len==6 && !memcmp(data,"queue",6));
 assert(a_media_command_take(cmd,data,32)==0);
 struct pin_media_info *info=(void *)(stack_mem+8192);memset(info,0,sizeof *info);
 info->size=sizeof *info;info->state=PIN_MEDIA_BUFFERING;info->art=(void *)(stack_mem+16384);info->art_w=2;info->art_h=2;
 assert(a_media_session_update(info)==0 && media_app_buffering(resident.id));
 info->art=(void *)foreign_stack;assert(a_media_session_update(info)==PIN_E_INVAL);
 struct pin_media_status *status=(void *)(stack_mem+24576);memset(status,0,sizeof *status);status->size=sizeof *status;
 assert(a_media_session_get(PIN_MEDIA_OWN_APP,status)==0 && status->state==PIN_MEDIA_BUFFERING);
 status->art_out=(void *)foreign_stack;status->art_cap=4;assert(a_media_session_get(PIN_MEDIA_OWN_APP,status)==PIN_E_INVAL);
 assert(a_media_session_end()==0);
 media_owner_gone(&resident);cur=&other;
 assert(a_media_command(PIN_MEDIA_CMD_CUSTOM,0,ui_mem,6)==PIN_E_NOENT);
 // No free inbox: registration must fail without reporting PH_READY.
 media_reset();int owners[MEDIA_INBOXES];
 for(int i=0;i<MEDIA_INBOXES;i++){char id[16];snprintf(id,sizeof id,"pin.%d",i);assert(!media_resident_register(&owners[i],id));}
 cur=&resident;B.app[0].phase=PH_INIT;
 assert(bg_micro_background(tick)==PIN_E_NOMEM && B.app[0].phase==PH_INIT);
 media_reset();puts("resident+guest ABI: exact table slots, owned stack bounds, registration/delayed queue and exit passed");
}
'''
with tempfile.TemporaryDirectory(prefix='resident-abi-')as d:
 c=Path(d)/'test.c';exe=Path(d)/'test.exe';c.write_text(pre+lookup+stack+register+table+guest_table+wrappers+post)
 subprocess.run([os.environ.get('CC','clang')]+shlex.split(os.environ.get('RESIDENT_TEST_FLAGS',''))+['-std=c11','-D_GNU_SOURCE','-Wall','-Wextra','-Werror','-Wno-unused-function','-Isrc/kernel',str(c),'src/kernel/media.c','-o',str(exe)],cwd=r,check=True)
 subprocess.run([str(exe)],check=True)

