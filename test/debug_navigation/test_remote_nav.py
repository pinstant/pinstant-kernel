"""Test real remote debug navigation parser/mailbox and shell-only ABI guards."""
from pathlib import Path
import os, subprocess, tempfile, shlex
r=Path(__file__).resolve().parents[2]
s=(r/'src/net/remote.c').read_text()
remote=s[s.index('static struct pin_debug_nav_cmd debug_cmd;'):s.index('static void h_tokens(')]
a=(r/'src/kernel/abi.c').read_text()
abi=a[a.index('static int debug_nav_shell(void)'):a.index('static const struct pin_debug_nav_api debug_nav_api=')]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pin_debug_nav.h"
#include "pin_abi.h"
#include "sysui.h"
#include "../lib/json.h"
#define USE_REMOTE 1
#define SLOT_GAME 0
#define SLOT_SHELL 1
#define SLOT_SAVER 2
#define PROG_RUNNING 1
struct rconn{char jbody[512];unsigned jlen;};
static unsigned tm=100,front=SLOT_SHELL,open=0,saver,migration,enabled=1,pending,wakes,opens,closes,logs;
static int code,lastpage=-99;static char body[128];
static uint32_t now_ms(void){return tm;}
static int remote_enabled(void){return enabled;}
static void dbg_log(const char*b){assert(b);logs++;}
static int migration_busy(void){return migration;}
static int loader_front(const char**id){(void)id;return (int)front;}
static int loader_request_pending(void){return pending;}
static int loader_overlay_active(void){return open;}
static int sysui_active_(void){return open;}
#define sysui_active sysui_active_
void sysui_overlay_open(int p){(void)p;assert(!"a remote request opens the overlay without the opening-press guard");}
void sysui_overlay_open_remote(int p){open=1;opens++;lastpage=p;}
void sysui_overlay_close(void){open=0;closes++;}
static int scrsave_running(void){return saver;}
static void scrsave_wake_any(const char*b){assert(b);wakes++;front=SLOT_SHELL;saver=0;}
typedef struct {int playable;} game_info_t;
static int games_find(const char*id){return !strcmp(id,"org.game")?1:!strcmp(id,"org.engine")?2:-1;}
static int games_internal(int i,game_info_t*g,const char**a,int*b,uint64_t*c){(void)a;(void)b;(void)c;g->playable=i==1;return 0;}
static void reply_err(struct rconn*c,int n,const char*why){(void)c;code=n;snprintf(body,sizeof body,"%s",why);}
static void reply(struct rconn*c,int n,const char*type,const char*b){(void)c;assert(!strcmp(type,"application/json"));code=n;snprintf(body,sizeof body,"%s",b);}
struct prog{int slot,state;uint64_t perms;};static struct prog shell={SLOT_SHELL,PROG_RUNNING,PIN_PERM_SYSTEM|PIN_PERM_APPS_MANAGE},*caller=&shell;
static struct prog*P(void){return caller;}static const void*valid;
static int prog_range_ok(const struct prog*p,const void*m,uint64_t n){return p&&m==valid&&n==sizeof(struct pin_debug_nav_cmd);}
'''
post=r'''
static void request(const char*js,int expected){struct rconn c={0};snprintf(c.jbody,sizeof c.jbody,"%s",js);c.jlen=(unsigned)strlen(c.jbody);h_debug_navigate(&c);assert(code==expected);}
int main(void){
 struct pin_debug_nav_cmd d={.size=sizeof d};valid=&d;
 request("{\"target\":\"dashboard.games\"}",503); // old dashboard doesn't claim support
 caller=0;assert(a_debug_nav_take(&d)==PIN_E_ACCES);caller=&shell;
 shell.slot=SLOT_GAME;assert(a_debug_nav_take(&d)==PIN_E_ACCES);shell.slot=SLOT_SHELL;
 shell.perms=PIN_PERM_SYSTEM;assert(a_debug_nav_take(&d)==PIN_E_ACCES);shell.perms|=PIN_PERM_APPS_MANAGE;
 assert(a_debug_nav_take(0)==PIN_E_INVAL);d.size--;assert(a_debug_nav_take(&d)==PIN_E_INVAL);d.size++;
 open=1;assert(a_debug_nav_take(&d)==PIN_E_ACCES);open=0;assert(a_debug_nav_take(&d)==0);
 request("{\"target\":\"app\",\"id\":\"org.missing\"}",404);request("{\"target\":\"app\",\"id\":\"org.engine\"}",409);
 request("{\"target\":\"app\",\"id\":\"org.game\"}",200);assert(strstr(body,"\"serial\":1"));
 request("{\"target\":\"dashboard.apps\"}",409);assert(a_debug_nav_take(&d)==1&&d.serial==1&&!strcmp(d.target,"app")&&!strcmp(d.id,"org.game"));
 assert(a_debug_nav_take(&d)==0);assert(a_debug_nav_report(2,0)==PIN_E_INVAL);assert(!a_debug_nav_report(1,-11));
 request("{\"target\":\"dashboard.settings.system\"}",200);tm+=5001;assert(a_debug_nav_take(&d)==0);
 request("{\"target\":\"dashboard.home\"}",200);enabled=0;assert(a_debug_nav_take(&d)==0);enabled=1;
 front=SLOT_GAME;request("{\"target\":\"dashboard.games\"}",409);
 request("{\"target\":\"overlay.devices\"}",200);assert(opens==1&&lastpage==SYSUI_PAGE_DEVICES&&strstr(body,"\"serial\":0"));
 request("{\"target\":\"overlay.close\"}",200);assert(closes==1&&!open);
 request("{\"target\":\"overlay.settings\"}",200);assert(opens==2&&lastpage==SYSUI_PAGE_SETTINGS);request("{\"target\":\"overlay.close\"}",200);assert(closes==2&&!open);opens=1;closes=1;
 front=SLOT_SAVER;saver=1;request("{\"target\":\"dashboard.details\",\"id\":\"org.game\"}",200);assert(wakes==1&&a_debug_nav_take(&d)==1&&!strcmp(d.id,"org.game"));
 request("{\"target\":\"dashboard.settings.theme\",\"id\":\"\"}",400);
 request("{\"target\":\"app\"}",400);request("{\"target\":\"app\",\"id\":\"../bad\"}",400);
 request("{\"target\":\"dashboard.home\\u0000bad\"}",400);request("{\"target\":\"overlay.close\\u0000\"}",400);
 request("{\"target\":\"dashboard.not-a-screen\"}",400);request("{\"target\":42}",400);
 request("{\"target\":\"app\",\"id\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}",400);
 migration=1;request("{\"target\":\"overlay.game\"}",503);migration=0;
 remote_debug_nav_reset();request("{\"target\":\"dashboard.games\"}",503);
 puts("remote debug: strict target/ID; busy/expired/off; authenticated-shell ABI bounds/permissions; safe wake and direct overlay PASS");
}
'''
with tempfile.TemporaryDirectory(prefix='debug-nav-') as td:
 p=Path(td);(p/'test.c').write_text(pre+remote+abi+post);exe=p/('test.exe' if os.name=='nt' else 'test')
 c=[os.environ.get('CC','clang'),'-DHOST','-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(r/'src/kernel'),str(p/'test.c'),str(r/'src/lib/json.c'),'-o',str(exe)]
 subprocess.run(c,check=True);subprocess.run([str(exe)],check=True)
