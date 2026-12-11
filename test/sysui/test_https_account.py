#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the kernel's real read-only store parser with synthetic account data."""
from pathlib import Path
import subprocess,sys
root=Path(__file__).resolve().parents[2]
s=(root/'src/kernel/shell_host.c').read_text()
a=s.index('#define KST_MAX');b=s.index('static char *kst_read',a)
x=s.index('static void kst_load(');y=s.index('void pin_shell_store_account(',x)
code=r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json.h"
static const char *fixture;
static uint64_t ticks;
static uint64_t read_cntpct(void){ticks+=3;return ticks;}
static uint64_t read_cntfrq(void){return 1;}
static int sysdrive_mounted(void){return 1;}
static void fake_read(void){}
static void(*st_read_file)(void)=fake_read;
static char *kst_read(const char*p,size_t*n){(void)p;*n=strlen(fixture);char*b=malloc(*n+1);memcpy(b,fixture,*n+1);return b;}
"""+s[a:b]+s[x:y]+r"""
static int checks;
static void check(int ok){checks++;if(!ok){fprintf(stderr,"FAIL account check %d\n",checks);exit(1);}}
int main(void){
 fixture="[{\"name\":\"Public Store\",\"url\":\"https://store.example\",\"account\":{\"token\":\"synthetic-fixture\",\"display\":\"Test Player\",\"username\":\"player\"}},{\"name\":\"LAN Store\",\"url\":\"http://192.0.2.1\",\"account\":{\"token\":\"synthetic-fixture\",\"username\":\"local-player\"}},{\"name\":\"Invalid\",\"url\":\"ftp://example.invalid\"}]";
 kst_load();check(n_kst==2);check(kst[0].signed_in);check(!strcmp(kst[0].user,"Test Player"));check(!strcmp(kst[0].url,"https://store.example"));check(kst[1].signed_in);check(!strcmp(kst[1].user,"local-player"));
 fixture="[{\"name\":\"Public\",\"url\":\"https://store.example\",\"account\":{\"display\":\"Stale Name\"}}]";
 kst_load();check(n_kst==1);check(!kst[0].signed_in);check(!kst[0].user[0]);
 printf("Kernel HTTPS account reader: %d checks passed (synthetic data only)\n",checks);return 0;}
"""
out=root/'build/host-https-account';out.mkdir(parents=True,exist_ok=True);c=out/'test.c';c.write_text(code);exe=out/('test.exe' if sys.platform=='win32' else 'test')
subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Wno-pointer-bool-conversion','-I'+str(root/'src/lib'),str(c),str(root/'src/lib/json.c'),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
