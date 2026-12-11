"""Exercise actual kernel migration entry guards; no disk operations."""
from pathlib import Path
import subprocess,tempfile
r=Path(__file__).resolve().parents[2];s=(r/'src/kernel/abi.c').read_text()
a=s.index('static int prog_range_ok(');b=s.index('static uint64_t us_now',a);bounds=s[a:b]
a=s.index('static int migration_access(');b=s.index('static int a_storage_device(',a)
pre=r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include "pin_abi.h"
#include "storage_migration_abi.h"
struct prog {uint64_t base,size,perms;};
static struct prog *cur;
static struct prog *P(void) {return cur;}
static int calls;
static int sdmigrate_plan(uint32_t flags,struct pin_storage_migration *out) {assert(flags==3);out->state=PIN_MIGRATION_SCANNING;calls++;return 9;}
static int sdmigrate_start(uint64_t token,uint32_t flags) {assert(token==123 && flags==3);calls++;return PIN_E_BUSY;}
static int sdmigrate_status(struct pin_storage_migration *out) {out->progress=200;calls++;return 0;}
'''
post=r'''
int main(void) {
 struct pin_storage_migration out={.size=sizeof out};
 struct prog p={(uintptr_t)&out,sizeof out,0};
 assert(a_storage_migration_plan(3,0)==PIN_E_ACCES);
 cur=&p;p.perms=PIN_PERM_STORAGE_ALL;assert(a_storage_migration_plan(3,0)==PIN_E_ACCES);
 p.perms=PIN_PERM_SYSTEM;assert(a_storage_migration_start(123,3)==PIN_E_ACCES);
 p.perms|=PIN_PERM_STORAGE_ALL;
 assert(a_storage_migration_plan(3,0)==PIN_E_INVAL);
 p.size--;assert(a_storage_migration_status(&out)==PIN_E_INVAL && !calls);p.size++;
 out.size=8;assert(a_storage_migration_plan(3,&out)==PIN_E_INVAL);out.size=sizeof out;
 assert(a_storage_migration_plan(3,&out)==9 && out.state==PIN_MIGRATION_SCANNING);
 assert(a_storage_migration_start(123,3)==PIN_E_BUSY);
 assert(!a_storage_migration_status(&out) && out.progress==200 && calls==3);
 puts("migration ABI: both permissions, owner bounds/size, arguments and backend errors passed");
}
'''
with tempfile.TemporaryDirectory(prefix='migration-abi-') as d:
 p=Path(d)/'test.c';e=Path(d)/'test.exe';p.write_text(pre+bounds+s[a:b]+post)
 subprocess.run(['clang','-std=c11','-Wall','-Wextra','-Werror','-I'+str(r/'src/kernel'),str(p),'-o',str(e)],check=True)
 subprocess.run([str(e)],check=True)
