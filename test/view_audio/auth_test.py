"""Compile the production WS handshake/auth dispatcher against a host transport. GPL-2.0+."""
from pathlib import Path
import os,subprocess,tempfile,shlex
root=Path(__file__).resolve().parents[2]
src=(root/'src/net/remote.c').read_text()
def section(a,b):
 i=src.index(a);return src[i:src.index(b,i)]
code=section('static void ws_close_code(','static void ws_bin_header(')+section('static void service_connections(','void remote_poll(')
preamble=r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "src/net/view_audio.h"
#include "src/kernel/audio_monitor.h"
enum {C_FREE=0,C_VIEW,C_VIEW_AUDIO,C_CLOSE};
#define RC_MAX 4
#define FG_VIEW 1
struct rconn {int authed,is_audio,audio_on,view_on,is_view,state;uint32_t olen,ooff,t_open;char path[64],upgrade[32],ws_key[64];};
static struct rconn conns[RC_MAX];
static int order[RC_MAX],steps;
static void conn_step(struct rconn*c,uint64_t end){assert(end==123);order[steps++]=(int)(c-conns);if(c->state==C_VIEW_AUDIO)c->state=C_CLOSE;}
static int closed_code,key_calls;static uint32_t tm;
static uint32_t now_ms(void){return tm;}
static void ws_frame(struct rconn*c,int op,const void*p,uint32_t n){(void)c;if(op==8){assert(n==2);closed_code=((const uint8_t*)p)[0]*256+((const uint8_t*)p)[1];}}
static void reply_err(struct rconn*c,int code,const char*m){(void)m;closed_code=code;c->state=C_CLOSE;}
static void sha1(const uint8_t*s,size_t n,uint8_t*out){(void)s;(void)n;memset(out,0,20);}
static void base64(const uint8_t*s,size_t n,char*out){(void)s;(void)n;strcpy(out,"fixture");}
static void outf(struct rconn*c,const char*f,...){(void)c;(void)f;}
static int view_open(void){return 0;}
static int view_hello(char*out,int n){return snprintf(out,n,"ok 1920 1080 960 540");}
static void view_msg(const char*m,uint32_t n){(void)m;(void)n;key_calls++;}
static int network_core(void){return 1;}
static int fg_message(int kind,const char*m,uint32_t n){(void)kind;(void)m;(void)n;key_calls++;return 0;}
static void remote_view_release(void){key_calls++;}
static int tok_check(const char*s){return strlen(s)==64 && s[0]=='1';}
static int vtok_check(struct rconn*c,const char*s){(void)c;return strlen(s)==64 && s[0]=='2';}
static void dbg_log(const char*s){(void)s;}
"""
tests=r"""
static struct rconn connection(void){struct rconn c={0};strcpy(c.path,"/v1/view/audio");strcpy(c.upgrade,"websocket");strcpy(c.ws_key,"fixture");return c;}
int main(void){
 struct rconn c=connection();view_start(&c);assert(closed_code==4001&&!audio_monitor_enabled());
 c=connection();h_view_ws(&c);assert(c.state==C_VIEW_AUDIO&&!audio_monitor_enabled());
 view_text(&c,(const uint8_t*)"a",1);assert(closed_code==4001&&!audio_monitor_enabled());
 c=connection();h_view_ws(&c);char auth[70]="auth ";memset(auth+5,'0',64);view_text(&c,(const uint8_t*)auth,69);assert(closed_code==4001&&!audio_monitor_enabled());
 c=connection();h_view_ws(&c);memset(auth+5,'1',64);view_text(&c,(const uint8_t*)auth,69);assert(c.authed&&c.audio_on&&audio_monitor_enabled());
 view_text(&c,(const uint8_t*)"k 4 1",5);view_text(&c,(const uint8_t*)"p 999",5);assert(!key_calls);
 struct rconn other=connection();h_view_ws(&other);view_text(&other,(const uint8_t*)auth,69);assert(closed_code==4009&&audio_monitor_enabled());
 view_audio_close();c=connection();h_view_ws(&c);memset(auth+5,'2',64);view_text(&c,(const uint8_t*)auth,69);assert(c.audio_on&&audio_monitor_enabled());view_audio_close();
 c=connection();c.authed=1;h_view_ws(&c);assert(c.audio_on&&audio_monitor_enabled());view_audio_close();
 memset(conns,0,sizeof conns);conns[0].state=C_VIEW;conns[1].state=C_VIEW;conns[3].state=C_VIEW_AUDIO;
 service_connections(123);assert(steps==3 && order[0]==3 && order[1]==0 && order[2]==1);
 puts("PASS production WS auth: no capture before auth, invalid-token rejection, paired/browser/header auth, one listener, no input dispatch, audio-first shared-budget fairness");return 0;
}
"""
# MSVC headers omit POSIX strings.h; remote uses libc strcasecmp on target.
if os.name=='nt':preamble=preamble.replace('#include <strings.h>','#define strcasecmp _stricmp')
with tempfile.TemporaryDirectory(prefix='view-auth-') as temp:
 c=Path(temp)/'auth.c';exe=Path(temp)/('auth.exe' if os.name=='nt' else 'auth')
 c.write_text(preamble+code+tests)
 subprocess.run([os.environ.get('CC','clang'),'-O2','-Wall','-Wextra','-Werror','-D_CRT_SECURE_NO_WARNINGS',*shlex.split(os.environ.get('TEST_CFLAGS','')),'-I'+str(root),str(c),str(root/'src/net/view_audio.c'),str(root/'src/kernel/audio_monitor.c'),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
