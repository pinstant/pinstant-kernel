"""Run production asynchronous upload commit logic and reboot guards."""
from pathlib import Path
import os, subprocess, tempfile
root = Path(__file__).resolve().parents[2]
src = (root/'src/net/remote.c').read_text()
def section(start,end):
    pos=src.index(start)
    return src[pos:src.index(end,pos)]
preamble=r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#define RC_MAX 4
enum {C_FREE,C_BODY,C_SEND,C_OSFLUSH};
enum {A_TRYBOOT=1,A_REBOOT};
struct rconn {int state,os_deploy,after,jlen; char jbody[100];};
static struct rconn conns[RC_MAX];
static uint32_t tm,pending,lost,gen=1;
static int mounted=1,prefer,result,want_tryboot=1,migrating;
static int reboot_no_save; /* {"save":false}: a_reboot skips the save-first stop */
static int migration_busy(void){return migrating;}
static uint32_t now_ms(void){return tm;}
static int sysdrive_write_pending(void){return pending;}
static uint32_t sysdrive_write_lost(void){return lost;}
static uint32_t sysdrive_generation(void){return gen;}
static int sysdrive_mounted(void){return mounted;}
static void sysdrive_prefer_writes(int on){prefer=on;}
static void dbg_log(const char*s){(void)s;}
static void reply(struct rconn*c,int code,const char*t,const char*b){(void)t;(void)b;c->state=C_SEND;result=code;}
static void reply_err(struct rconn*c,int code,const char*s){reply(c,code,"",s);}
#define PIN_XFER_UPLOAD 1u
#define PIN_XFER_DONE 1u
#define PIN_XFER_FAILED 2u
static int xfer_state=-1; /* the transfer card's last report (xfer.c) */
static int xfer_report(const char*o,uint32_t id,uint32_t k,uint32_t st,uint32_t f,uint64_t d,uint64_t t,const char*ti,const char*de)
{(void)o;(void)id;(void)k;(void)f;(void)d;(void)t;(void)ti;(void)de;xfer_state=(int)st;return 0;}
typedef int json_tok_t;
static int json_parse(const char*s,int n,json_tok_t*t,int cap){(void)s;(void)n;(void)t;(void)cap;return 1;}
static int json_obj_get(const char*s,json_tok_t*t,int n,int z,const char*k){(void)s;(void)t;(void)n;(void)z;(void)k;return 0;}
static void json_bool(const char*s,json_tok_t*t,int*b){(void)s;(void)t;*b=want_tryboot;}
'''
state=section('// A slow USB key','static struct tcp_pcb *listener;')
flush=section('static void os_flush_step(void)','static void reply_ok')
# The next section marker follows this one production function.
reboot=section('static void h_reboot(struct rconn *c)','// ---------------------------------------------------------- files')
tests=r'''
static void begin(void){
 memset(conns,0,sizeof conns);memset(&os_flush,0,sizeof os_flush);
 tm=0;pending=100;lost=0;gen=1;mounted=1;result=0;prefer=1;os_boot_unsafe=1;
 conns[0].state=C_OSFLUSH;os_flush.active=1;os_flush.client=&conns[0];
 os_flush.generation=gen;os_flush.last_pending=pending;
}
int main(void){
 begin();migrating=1;h_reboot(&conns[1]);assert(result==503);migrating=0;
 begin();os_flush_step();assert(!result&&os_upload_busy());
 h_reboot(&conns[1]);assert(result==409);result=0;
 for(int i=0;i<40;i++){tm+=10000;pending--;os_flush_step();assert(!result&&os_flush.active);}
 os_flush.xid=7;pending=0;os_flush_step();assert(result==200&&!os_upload_busy()&&!prefer&&!os_boot_unsafe);
 assert(xfer_state==PIN_XFER_DONE&&!os_flush.xid); /* the transfer card says it is saved */
 result=0;conns[1].jlen=1;h_reboot(&conns[1]);assert(result==200&&conns[1].after==A_TRYBOOT);
 begin();os_flush.xid=8;tm=15000;os_flush_step();assert(result==503&&os_boot_unsafe&&!prefer&&xfer_state==PIN_XFER_FAILED);
 result=0;conns[1].jlen=1;h_reboot(&conns[1]);assert(result==409); /* failed upload cannot tryboot */
 begin();for(int i=0;i<60;i++){tm+=10000;pending--;os_flush_step();}
 assert(result==503); /* progress cannot extend overall 10 minute cap */
 begin();os_upload_detach(&conns[0]);conns[0].state=C_FREE;
 assert(os_upload_busy()); /* retry is blocked even after disconnect */
 conns[0].state=C_BODY;pending=0;os_flush_step();assert(!result&&!prefer&&!os_boot_unsafe);
 assert(conns[0].state==C_BODY&&!os_upload_busy()); /* reused connection gets no stale reply */
 begin();lost++;pending=0;os_flush_step();assert(result==503);
 begin();gen++;pending=0;os_flush_step();assert(result==503);
 begin();mounted=0;pending=0;os_flush_step();assert(result==503);
 begin();tm=0xfffffff0u;os_flush.start=os_flush.progress=tm;tm+=15000;os_flush_step();assert(result==503);
 begin();os_flush.active=0;conns[0].state=C_BODY;conns[0].os_deploy=1;
 assert(os_upload_busy());os_upload_detach(&conns[0]);assert(!os_upload_busy());
 puts("OS commit: nonblocking progress, stall/cap, disconnect/retry, reuse, lost writes, drive change and reboot guards passed");
}
'''
with tempfile.TemporaryDirectory(prefix='os-upload-host-') as temp:
    c=Path(temp)/'upload.c';exe=Path(temp)/'upload.exe'
    c.write_text(preamble+state+flush+reboot+tests)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)


