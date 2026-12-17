#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "store_backup_host.h"
#include "../../src/kernel/store_backup.c"
#include "../../src/net/remote_secret.h"
#include "../../src/kernel/syspolicy.h"
static struct node nodes[32];
static int fail_write,fail_sync,fail_flush,fail_close,fail_rename,card=1,mounted=1;
static unsigned gen=1;
static int flush_calls,corrupt_marker;
static struct node *find(const char *s){for(unsigned i=0;i<32;i++)if(nodes[i].alive&&!strcmp(nodes[i].path,s))return &nodes[i];return 0;}
static struct node *make(const char *s){assert(strlen(s)<300);assert(!find(s));for(unsigned i=0;i<32;i++)if(!nodes[i].alive){memset(&nodes[i],0,sizeof nodes[i]);memcpy(nodes[i].path,s,strlen(s)+1);nodes[i].alive=1;return &nodes[i];}assert(0);return 0;}
FRESULT f_stat(const char *s,FILINFO *f){struct node *n=find(s);if(!n)return FR_NO_FILE;memset(f,0,sizeof *f);f->fsize=n->size;f->fattrib=n->dir?AM_DIR:0;const char *leaf=strrchr(s,'/');leaf=leaf?leaf+1:s;memcpy(f->fname,leaf,strlen(leaf)+1);return FR_OK;}
FRESULT f_open(FIL *f,const char *s,unsigned mode){struct node *n=find(s);if(mode&FA_CREATE_NEW){if(n)return FR_EXIST;n=make(s);}if(!n)return FR_NO_FILE;f->node=n;f->pos=0;return FR_OK;}
FRESULT f_read(FIL *f,void *p,UINT cap,UINT *n){*n=f->node->size-f->pos;if(*n>cap)*n=cap;memcpy(p,f->node->data+f->pos,*n);f->pos+=*n;return FR_OK;}
FRESULT f_write(FIL *f,const void *p,UINT n,UINT *w){if(fail_write==1 || (fail_write==2 && strstr(f->node->path,"complete.pending"))){*w=0;return FR_DISK_ERR;}assert(n<=sizeof f->node->data-f->pos);memcpy(f->node->data+f->pos,p,n);f->pos+=n;f->node->size=f->pos;*w=n;return FR_OK;}
FRESULT f_sync(FIL *f){(void)f;return fail_sync==1 || (fail_sync==2 && strstr(f->node->path,"complete.pending"))?FR_DISK_ERR:FR_OK;}
FRESULT f_close(FIL *f){(void)f;return fail_close==1 || (fail_close==2 && strstr(f->node->path,"complete.pending"))?FR_DISK_ERR:FR_OK;}
FRESULT f_mkdir(const char *s){if(find(s))return FR_EXIST;make(s)->dir=1;return FR_OK;}
FRESULT f_unlink(const char *s){struct node *n=find(s);if(!n)return FR_NO_FILE;n->alive=0;return FR_OK;}
FRESULT f_rename(const char *a,const char *b){if(fail_rename)return FR_DISK_ERR;struct node *n=find(a);if(!n)return FR_NO_FILE;if(find(b))return FR_EXIST;memcpy(n->path,b,strlen(b)+1);if(corrupt_marker && strstr(b,"complete.bin"))n->data[0]^=1;return FR_OK;}
int storage_fs_mounted(void){return card;}
int sysdrive_mounted(void){return mounted;}
uint32_t sysdrive_generation(void){return gen;}
uint32_t sysdrive_write_lost(void){return 0;}
int sysdrive_flush(uint32_t t){assert(t==10000);flush_calls++;return !(fail_flush==1 || (fail_flush==2 && flush_calls==2));}
static void put(const char *p,const char *s){struct node *n=make(p);n->size=(unsigned)strlen(s);memcpy(n->data,s,n->size);}
static void fresh(void){memset(nodes,0,sizeof nodes);cached=busy=0;gen++;card=mounted=1;fail_write=fail_sync=fail_flush=fail_close=fail_rename=0;flush_calls=corrupt_marker=0;
 put(sources[0],"[{fake-account-opaque}]");put(sources[4],"{fake-legacy}");}
static void intact(void){assert(find(sources[0])->size==strlen("[{fake-account-opaque}]"));assert(!memcmp(find(sources[0])->data,"[{fake-account-opaque}]",strlen("[{fake-account-opaque}]")));}
int main(void){
 fresh();assert(!store_backup_before_store_mutation("1:/system/unrelated",0));assert(!find(BK_DIR));
 assert(!store_backup_before_store_mutation(sources[1],0));assert(find(BK_DIR "/complete.bin"));intact();
 assert(find(copies[0])->size==find(sources[0])->size);assert(!memcmp(find(copies[0])->data,find(sources[0])->data,find(copies[0])->size));
 assert(find(copies[4]));struct bk_meta meta;assert(!exact_read(BK_DIR "/complete.bin",&meta,sizeof meta));assert(meta.e[0].state==1&&meta.e[1].state==0&&meta.e[4].state==1);
 // A later mutation never replaces the first checkpoint, including after reboot.
 find(sources[0])->data[0]='X';cached=0;gen++;assert(!store_backup_before_store_mutation(sources[0],0));assert(find(copies[0])->data[0]=='[');
 find(copies[0])->data[0]='!';cached=0;gen++;assert(store_backup_before_store_mutation(sources[0],0)==PIN_E_IO);
 for(int fault=0;fault<5;fault++){
  fresh();if(fault==0)fail_write=1;if(fault==1)fail_sync=1;if(fault==2)fail_flush=1;if(fault==3)fail_close=1;if(fault==4)fail_rename=1;
  assert(store_backup_before_store_mutation(sources[1],0)==PIN_E_IO);assert(!find(BK_DIR "/complete.bin"));intact();
 }
 for(int fault=0;fault<5;fault++) {
  fresh();if(fault==0)fail_write=2;if(fault==1)fail_sync=2;if(fault==2)fail_close=2;if(fault==3)fail_flush=2;if(fault==4)corrupt_marker=1;
  assert(store_backup_before_store_mutation(sources[1],0)==PIN_E_IO);assert(!find(BK_DIR "/complete.bin"));intact();
 }
 fresh();put(copies[0],"partial-wrong");assert(store_backup_before_store_mutation(sources[0],0)==PIN_E_IO);assert(!memcmp(find(copies[0])->data,"partial-wrong",13));assert(!find(BK_DIR "/complete.bin"));
 fresh();card=0;assert(!store_backup_before_store_mutation(sources[0],0));assert(!exact_read(BK_DIR "/complete.bin",&meta,sizeof meta));assert(meta.e[4].state==2);
 fresh();mounted=0;assert(store_backup_before_store_mutation(sources[0],0)==PIN_E_GONE);assert(!find(BK_DIR));assert(!store_backup_before_store_mutation("0:/pinstant/account.json",0));
 fresh();busy=1;assert(store_backup_before_store_mutation(sources[0],0)==PIN_E_BUSY);busy=0;
 assert(is_store("1:/SYSTEM/STORES.JSON. "));assert(is_store("/pinstant/system/stores.json"));assert(is_store("0:/pinstant/system/stores.json.pin-tmp"));assert(!is_store("1:/system/not-stores.json"));assert(credential_leaf("STORES.JSON.PIN-TMP. ",0));
 const char *secret[]={"system/stores.json","system/STORES.JSON.PIN-TMP. ","system/remote.json.bak","pinstant/account.json","system/store-migration-backup/complete.bin","SYSTEM\\STORE-MIGRATION-BACKUP.PIN-TMP\\x"};
 for(unsigned i=0;i<sizeof secret/sizeof secret[0];i++)assert(remote_secret_path(secret[i]));
 assert(!remote_secret_path("games/store-example.json"));
 assert(!syspolicy_allowed(PIN_PERM_NET,"store-migration-backup/complete.bin",0,1));assert(!syspolicy_allowed(PIN_PERM_SAVES_ALL,"store-migration-backup/system-stores.bin",1,1));
 puts("store snapshot: immutable opaque copies, CRC readback, absent/unavailable, fault refusal and secret policy passed");return 0;
}
