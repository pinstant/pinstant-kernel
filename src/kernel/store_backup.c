// First store mutation preserves opaque inputs locally; no remote or public ABI.
// GPL-2.0-or-later.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef STORE_BACKUP_HOST
#include "store_backup_host.h"
#else
#include "storage_int.h"
#include "sysdrive.h"
#include "pin_abi.h"
#endif
#include "store_backup.h"
#define BK_DIR SYS_DRV "/system/store-migration-backup"
#define BK_LIMIT (256u * 1024u)
#define BK_N 6
struct bk_entry { uint32_t state, bytes, crc; }; // 0 absent,1 copied,2 card unavailable
struct bk_meta { uint32_t magic, version; struct bk_entry e[BK_N]; uint32_t crc; };
static const char *const sources[BK_N] = {
 SYS_DRV "/system/stores.json", SYS_DRV "/system/stores.json.pin-tmp",
 "0:/pinstant/system/stores.json", "0:/pinstant/system/stores.json.pin-tmp",
 "0:/pinstant/account.json", "0:/pinstant/account.json.pin-tmp"
};
static const char *const copies[BK_N] = {
 BK_DIR "/system-stores.bin", BK_DIR "/system-temp.bin", BK_DIR "/card-stores.bin",
 BK_DIR "/card-temp.bin", BK_DIR "/legacy-account.bin", BK_DIR "/legacy-temp.bin"
};
static int busy, cached, created;
static uint32_t cached_generation;
static uint32_t crc_bytes(uint32_t c, const void *data, unsigned n)
{
 const unsigned char *s=data;
 while(n--) { c ^= *s++; for(int k=0;k<8;k++) c=(c>>1)^(0xedb88320u & (0u-(c&1))); }
 return c;
}
static int checksum(const char *path, struct bk_entry *e)
{
 FILINFO fi; FRESULT r=f_stat(path,&fi);
 if(r==FR_NO_FILE || r==FR_NO_PATH) { memset(e,0,sizeof *e);return 0; }
 if(r!=FR_OK || (fi.fattrib & AM_DIR) || fi.fsize>BK_LIMIT)return PIN_E_IO;
 FIL f; if(f_open(&f,path,FA_READ)!=FR_OK)return PIN_E_IO;
 unsigned char buf[2048]; uint32_t crc=~0u,total=0;int ok=1;
 for(;;) { UINT n=0;if(f_read(&f,buf,sizeof buf,&n)!=FR_OK){ok=0;break;}
  if(n>BK_LIMIT-total){ok=0;break;}total+=n;crc=crc_bytes(crc,buf,n);if(n<sizeof buf)break; }
 if(f_close(&f)!=FR_OK)ok=0;
 if(!ok || total!=fi.fsize)return PIN_E_IO;
 *e=(struct bk_entry){1,total,~crc};return 0;
}
static int same(const struct bk_entry *a,const struct bk_entry *b)
{return a->state==b->state && a->bytes==b->bytes && a->crc==b->crc;}
static int exact_read(const char *path,void *data,unsigned size)
{
 FIL f;FILINFO fi;if(f_stat(path,&fi)!=FR_OK || fi.fsize!=size || f_open(&f,path,FA_READ)!=FR_OK)return PIN_E_IO;
 UINT n=0;int r=f_read(&f,data,size,&n)!=FR_OK || n!=size; if(f_close(&f)!=FR_OK)r=1;return r?PIN_E_IO:0;
}
static int write_new(const char *path,const void *data,unsigned size)
{
 FIL f;if(f_open(&f,path,FA_WRITE|FA_CREATE_NEW)!=FR_OK)return PIN_E_IO;
 UINT n=0;int r=f_write(&f,data,size,&n)!=FR_OK || n!=size;
 if(!r && f_sync(&f)!=FR_OK)r=1;if(f_close(&f)!=FR_OK)r=1;return r?PIN_E_IO:0;
}
static int copy_new(unsigned i,const struct bk_entry *expected)
{
 struct bk_entry got;int r=checksum(copies[i],&got);if(r)return r;
 if(got.state) return same(&got,expected)?0:PIN_E_IO; // resume without clobber
 FIL in,out;if(f_open(&in,sources[i],FA_READ)!=FR_OK)return PIN_E_IO;
 if(f_open(&out,copies[i],FA_WRITE|FA_CREATE_NEW)!=FR_OK){f_close(&in);return PIN_E_IO;}
 unsigned char b[2048];int ok=1;uint32_t total=0;
 for(;;){UINT n=0,w=0;if(f_read(&in,b,sizeof b,&n)!=FR_OK){ok=0;break;}
  if(n>expected->bytes-total){ok=0;break;}total+=n;
  if(n && (f_write(&out,b,n,&w)!=FR_OK || w!=n)){ok=0;break;}if(n<sizeof b)break;}
 if(f_close(&in)!=FR_OK)ok=0;if(ok && f_sync(&out)!=FR_OK)ok=0;if(f_close(&out)!=FR_OK)ok=0;
 if(!ok || checksum(copies[i],&got) || !same(&got,expected))return PIN_E_IO;
 // Detect a changed source before committing the immutable snapshot.
 if(checksum(sources[i],&got) || !same(&got,expected))return PIN_E_IO;return 0;
}
static int snapshot(void)
{
 FILINFO fi;struct bk_meta m;
 FRESULT exists=f_stat(BK_DIR "/complete.bin",&fi);
 if(exists==FR_OK) {
  if(exact_read(BK_DIR "/complete.bin",&m,sizeof m) || m.magic!=0x314b4253 || m.version!=1 ||
     m.crc!=~crc_bytes(~0u,&m,sizeof m-sizeof m.crc))return PIN_E_IO;
  for(unsigned i=0;i<BK_N;i++)if(m.e[i].state==1){struct bk_entry got;if(checksum(copies[i],&got)||!same(&got,&m.e[i]))return PIN_E_IO;}
  return 0;
 }
 if(exists!=FR_NO_FILE && exists!=FR_NO_PATH)return PIN_E_IO;
 FRESULT r=f_mkdir(BK_DIR);if(r!=FR_OK && r!=FR_EXIST)return PIN_E_IO;
 memset(&m,0,sizeof m);m.magic=0x314b4253;m.version=1;
 for(unsigned i=0;i<BK_N;i++) {
  if(i>=2 && !storage_fs_mounted()){m.e[i].state=2;continue;}
  if(checksum(sources[i],&m.e[i]))return PIN_E_IO;
  if(m.e[i].state && copy_new(i,&m.e[i]))return PIN_E_IO;
 }
 m.crc=~crc_bytes(~0u,&m,sizeof m-sizeof m.crc);
 // An interrupted metadata temp is never treated as completion. It contains
 // only sizes/CRCs, but remains inside the same protected directory.
 r=f_unlink(BK_DIR "/complete.pending");if(r!=FR_OK && r!=FR_NO_FILE)return PIN_E_IO;
 if(write_new(BK_DIR "/complete.pending",&m,sizeof m) || !sysdrive_flush(10000)) {
  f_unlink(BK_DIR "/complete.pending");return PIN_E_IO;
 }
 if(f_rename(BK_DIR "/complete.pending",BK_DIR "/complete.bin")!=FR_OK)return PIN_E_IO;
 if(!sysdrive_flush(10000)){f_unlink(BK_DIR "/complete.bin");return PIN_E_IO;}
 struct bk_meta check;
 created=1;
 if(exact_read(BK_DIR "/complete.bin",&check,sizeof check) || memcmp(&m,&check,sizeof m)) {
  f_unlink(BK_DIR "/complete.bin");return PIN_E_IO;
 }
 return 0;
}
static int credential_leaf(const char *s,int legacy)
{
 char name[64];size_t n=strlen(s);if(n>=sizeof name)return 0;
 for(size_t i=0;i<n;i++){char c=s[i];name[i]=c>='A'&&c<='Z'?(char)(c+32):c;}
 while(n && (name[n-1]=='.'||name[n-1]==' '))n--;name[n]=0;
 return legacy ? (!strcmp(name,"account.json") || !strcmp(name,"account.json.pin-tmp")) :
                 (!strcmp(name,"stores.json") || !strcmp(name,"stores.json.pin-tmp"));
}
static int is_store(const char *path)
{
 if(!path)return 0;
 char norm[300];unsigned n=0;
 for(const char *s=path;*s && n+1<sizeof norm;s++) {
  char c=*s;if(c>='A'&&c<='Z')c=(char)(c+32);if(c=='\\')c='/';
  if(c=='/')while(n && (norm[n-1]=='.'||norm[n-1]==' '))n--;
  norm[n++]=c;
 }
 while(n && (norm[n-1]=='.'||norm[n-1]==' '))n--;norm[n]=0;
 const char *leaf=0;int legacy=0;
 if(!strncmp(norm,"1:/system/",10))leaf=norm+10;
 else if(!strncmp(norm,"/pinstant/system/",17))leaf=norm+17;
 else if(!strncmp(norm,"0:/pinstant/system/",19))leaf=norm+19;
 if(!leaf && !strncmp(norm,"/pinstant/",10)){leaf=norm+10;legacy=1;}
 if(!leaf && !strncmp(norm,"0:/pinstant/",12)){leaf=norm+12;legacy=1;}
 if(!leaf || strchr(leaf,'/'))return 0;
 if(credential_leaf(leaf,legacy))return 1;
 FILINFO fi;return f_stat(path,&fi)==FR_OK && credential_leaf(fi.fname,legacy);
}
int store_backup_is_store(const char *path) { return is_store(path); }
int store_backup_before_store_mutation(const char *from,const char *to)
{
 if(!is_store(from) && !is_store(to))return 0;
 if(!sysdrive_mounted()) {
  // Card-only legacy sign-in is unchanged; libpinsys defers NAS migration
  // until a protected system drive exists.
  return (from && !strncmp(from,"1:",2)) || (to && !strncmp(to,"1:",2)) ? PIN_E_GONE : 0;
 }
 if(cached && cached_generation==sysdrive_generation())return 0;
 if(busy)return PIN_E_BUSY;
 uint32_t generation=sysdrive_generation(), lost=sysdrive_write_lost();
 busy=1;created=0;int r=snapshot();busy=0;
 if(!r && (!sysdrive_mounted() || generation!=sysdrive_generation() || lost!=sysdrive_write_lost())) {
  if(created && sysdrive_mounted() && generation==sysdrive_generation()) f_unlink(BK_DIR "/complete.bin");
  r=PIN_E_IO;
 }
 if(!r){
  cached=1;cached_generation=sysdrive_generation();
  st_log("stores: protected local pre-write snapshot %s",created?"created":"verified");
 }else st_log("stores: local snapshot refused (%d); store mutation blocked",r);
 return r;
}
