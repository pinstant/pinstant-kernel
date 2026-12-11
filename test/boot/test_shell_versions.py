#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise production boot discovery with more than sixteen shell versions."""
from pathlib import Path
import subprocess,sys
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/sysboot.c').read_text();a=s.index('static int list_versions(');b=s.index('static void rec_set(',a)
code=r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SHELLS_DIR "shells"
#define AM_DIR 16
#define FR_OK 0
typedef struct {int i;} DIR;
typedef struct {char fname[64];int fattrib;} FILINFO;
static int count,order,checks;
static int f_opendir(DIR*d,const char*p){(void)p;d->i=0;return FR_OK;}
static int f_readdir(DIR*d,FILINFO*f){int i=d->i++;f->fattrib=AM_DIR;
 if(i<count){int v=order==0?i+1:order==1?count-i:(i*37)%count+1;snprintf(f->fname,sizeof f->fname,"%d",v);}
 else {const char*extra[]={"archive-v1","-1","9999.origin","99999",""};int k=i-count;snprintf(f->fname,sizeof f->fname,"%s",extra[k<5?k:4]);if(k==3)f->fattrib=0;}
 return FR_OK;}
static void f_closedir(DIR*d){(void)d;}
"""+s[a:b]+r"""
static void check(int ok){checks++;if(!ok){fprintf(stderr,"FAIL check %d\n",checks);exit(1);}}
int main(void){int sizes[]={0,1,16,17,24,1000};long v[17];
 for(int c=0;c<6;c++)for(order=0;order<3;order++){
  count=sizes[c];int n=list_versions("org.pinstant.dashboard",v,16),wanted=count<16?count:16;
  check(n==wanted);for(int i=0;i<n;i++)check(v[i]==count-i);
 }
 check(list_versions("dashboard",v,0)==0);count=1000;order=0;int n=list_versions("dashboard",v,16);
 n=include_requested_version(v,n,17,3);check(n==17&&v[16]==3);check(v[0]==1000&&v[15]==985);
 check(include_requested_version(v,n,17,1000)==17);check(include_requested_version(v,n,17,-1)==17);
 printf("Boot shell discovery: %d checks passed (1000 versions, explicit old pin)\n",checks);return 0;}
"""
out=root/'build/host-boot-shell-versions';out.mkdir(parents=True,exist_ok=True);c=out/'test.c';c.write_text(code);exe=out/('test.exe' if sys.platform=='win32' else 'test')
subprocess.run(['clang','-std=c11','-Wall','-Wextra',str(c),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
