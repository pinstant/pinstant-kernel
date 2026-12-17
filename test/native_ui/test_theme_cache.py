"""The system-owned theme cache reloads on config mutation or drive change, not every draw."""
from pathlib import Path
import os,subprocess,tempfile,shlex
r=Path(__file__).resolve().parents[2];s=(r/'src/kernel/guest.c').read_text();cache=s[s.index('static uint32_t theme_generation=1;'):s.index('static int is_guest(',s.index('static uint32_t theme_generation=1;'))];getter=s[s.index('int guest_abi_theme_get('):s.index('int guest_abi_micro_notify_at(',s.index('int guest_abi_theme_get('))]
# Just the production case-insensitive comparator (plus lower-case helper).
start=s.index('static int lc(');end=s.index('\n}',s.index('static int ieq(',start))+2;ieq=s[start:end]
pre=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "guest.h"
#include "pin_abi.h"
#define THEME_CFG "1:/system/config/theme.json"
static struct {struct guest_theme theme;int theme_read;uint32_t theme_seen,theme_drive;}G;
static uint32_t drive=1;static int reads;static const char*data="{\"mode\":\"dark\",\"accent\":\"#123456\"}";
static uint32_t sysdrive_generation(void){return drive;}
static uint32_t window_glass_flag(void){return 0;}
static char*st_read_file(const char*path,size_t cap,size_t*n){assert(!strcmp(path,THEME_CFG)&&cap==8192);reads++;*n=strlen(data);char*b=malloc(*n+1);assert(b);memcpy(b,data,*n+1);return b;}
'''
post=r'''
int main(void){struct guest_theme t={.size=sizeof t};assert(!guest_abi_theme_get(&t)&&reads==1&&t.mode==GUEST_THEME_DARK);unsigned accent=t.color[GTC_ACCENT];
 data="{\"mode\":\"light\",\"accent\":\"#008844\"}";for(int i=0;i<100;i++)assert(!guest_abi_theme_get(&t));assert(reads==1&&t.mode==GUEST_THEME_DARK);
 guest_theme_path_changed("1:/other.json");assert(!guest_abi_theme_get(&t)&&reads==1);
 guest_theme_path_changed("1:/SYSTEM/CONFIG/THEME.JSON");assert(!guest_abi_theme_get(&t)&&reads==2&&t.mode==GUEST_THEME_LIGHT&&t.color[GTC_ACCENT]!=accent);
 drive++;assert(!guest_abi_theme_get(&t)&&reads==3);puts("Theme cache: exact mutation invalidation, current mode/accent, no repeated reads, drive-generation refresh PASS");}
'''
with tempfile.TemporaryDirectory(prefix='theme-cache-') as td:
 p=Path(td);(p/'test.c').write_text(pre+ieq+cache+getter+post);exe=p/('test.exe' if os.name=='nt' else 'test');cmd=[os.environ.get('CC','clang'),'-DHOST','-DGUEST_HOST','-O1','-g','-Wall','-Wextra','-Werror',*shlex.split(os.environ.get('SANITIZE','')),'-I'+str(r/'src/kernel'),str(p/'test.c'),str(r/'src/kernel/guest.c'),str(r/'src/lib/json.c'),'-o',str(exe)];subprocess.run(cmd,check=True);subprocess.run([str(exe)],check=True)
