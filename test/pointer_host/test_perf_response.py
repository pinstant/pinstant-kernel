"""Production perf response remains valid with large pointer/core statistics."""
from pathlib import Path
import json, os, subprocess, tempfile
r=Path(__file__).resolve().parents[2]
s=(r/'src/net/remote.c').read_text()
s=s[s.index('static void h_perf(struct rconn *c)'):s.index('// ----------------------------------------------------- browser viewer')]
pre=r'''
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>
struct rconn {int unused;};struct net_status {unsigned rx_frames,tx_frames,rx_errors,rx_ring_full,rx_no_pbuf;};
static void net_status(struct net_status*n){memset(n,0,sizeof *n);}
static unsigned fps_x10(void){return 600;}static unsigned frame_us_max(void){return 16384;}
static unsigned mbox_get_temp(void){return 60000;}static unsigned mbox_get_throttled(void){return 0;}
#define MBOX_CLK_ARM 0
static unsigned mbox_get_clock(int x){(void)x;return 1500000000;}
static unsigned long long klog_head(void){return 100000;}
static int payload=1800;
int bgsched_perf_json(char*b,int n) __attribute__((weak));
int bgsched_perf_json(char*b,int n){int len=payload+12;if(len>=n){memset(b,'x',n-1);b[n-1]=0;return n-1;}memset(b,'a',len);memcpy(b,"{\"v\":\"",6);b[len-2]='"';b[len-1]='}';b[len]=0;return len;}
static void reply(struct rconn*c,int code,const char*type,const char*body){(void)c;assert(code==200&&!strcmp(type,"application/json"));puts(body);}
'''
post='int main(void){struct rconn c={0};h_perf(&c);payload=100000;h_perf(&c);return 0;}'
with tempfile.TemporaryDirectory(prefix='perf-response-') as td:
 p=Path(td);(p/'test.c').write_text(pre+s+post);exe=p/('test.exe' if os.name=='nt' else 'test')
 subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',str(p/'test.c'),'-o',str(exe)],check=True)
 rows=[json.loads(x) for x in subprocess.check_output([str(exe)],text=True).splitlines() if x.strip()]
 assert len(rows)==2 and len(rows[0]['bg']['v'])>1536 and rows[0]['ok'] and rows[1]['ok'] and 'bg' not in rows[1]
 print('perf response: expanded core/pointer payload and oversized nesting fallback valid JSON PASS')
