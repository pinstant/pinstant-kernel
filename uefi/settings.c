// SPDX-License-Identifier: GPL-2.0-or-later
// The shell can replace stores.json only. No writable ROM tree or EFI path
// comes from the marketplace. Keep the previous complete copy on power loss.
#include "network.h"
#include <pinstant/pin.h>
#include "../src/lib/sha256.h"
#include <string.h>

extern EFI_FILE_HANDLE pc_boot_volume(void);
extern int ktls_plat_time(int64_t *);
static CHAR16 *const paths[]={L"\\EFI\\PINSTANT\\STORES.A",L"\\EFI\\PINSTANT\\STORES.B"};
struct record {uint8_t digest[32];uint32_t seq,n;char bytes[32768];};
static struct record saved,stage;
static unsigned pos;
static int mode;
static int valid(const struct record *r,UINTN len){
    if(len<offsetof(struct record,bytes)||!r->seq||!r->n||
       r->n>sizeof r->bytes||len<offsetof(struct record,bytes)+r->n)return 0;
    uint8_t hash[32];
    sha256(&r->seq,8+r->n,hash);
    return !memcmp(hash,r->digest,32);
}
static void load(void){
    EFI_FILE_HANDLE root=pc_boot_volume(),file;
    if(!root)return;
    for(int i=0;i<2;i++){
        if(EFI_ERROR(root->Open(root,&file,paths[i],EFI_FILE_MODE_READ,0)))continue;
        UINTN n=sizeof stage;
        if(!EFI_ERROR(file->Read(file,&n,&stage))&&valid(&stage,n)&&stage.seq>saved.seq)saved=stage;
        file->Close(file);
    }
}
static int commit(uint32_t root,const char *from,const char *to){
    EFI_FILE_HANDLE vol=pc_boot_volume(),file;
    if(root!=PIN_ROOT_SYSTEM||strcmp(from,"stores.json.pin-tmp")||strcmp(to,"stores.json")||
       !stage.n||!vol||mode)return PIN_E_ACCES;
    stage.seq=saved.seq+1;
    sha256(&stage.seq,8+stage.n,stage.digest);
    if(EFI_ERROR(vol->Open(vol,&file,paths[stage.seq&1],
                 EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE|EFI_FILE_MODE_CREATE,0)))return PIN_E_IO;
    // A fixed record also clears any old data beyond a shorter JSON document.
    UINTN n=sizeof stage;
    int ok=!EFI_ERROR(file->Write(file,&n,&stage))&&n==sizeof stage&&!EFI_ERROR(file->Flush(file));
    if(EFI_ERROR(file->Close(file))||!ok)return PIN_E_IO;
    saved=stage;
    return 0;
}
static int stat_file(uint32_t root,const char *path,struct pin_stat *s){
    if(!pc_boot_volume())return PIN_E_IO;
    if(root==PIN_ROOT_CARD&&!strcmp(path,"pinstant")){
        *s=(struct pin_stat){.type=PIN_FT_DIR};return 0;
    }
    if(root!=PIN_ROOT_SYSTEM||strcmp(path,"stores.json")||!saved.seq)return PIN_E_NOENT;
    *s=(struct pin_stat){.size=saved.n,.type=PIN_FT_FILE};return 0;
}
static int open_file(uint32_t root,const char *path,uint32_t flags){
    if(mode||root!=PIN_ROOT_SYSTEM||!pc_boot_volume())return PIN_E_ACCES;
    if(flags==PIN_O_READ&&!strcmp(path,"stores.json")&&saved.seq)mode=1;
    else if(flags==(PIN_O_WRITE|PIN_O_CREATE|PIN_O_TRUNC)&&!strcmp(path,"stores.json.pin-tmp")){
        memset(&stage,0,sizeof stage);mode=2;
    }else return PIN_E_ACCES;
    pos=0;
    return mode;
}
static int64_t read_file(int fd,void *p,uint64_t n){
    if(fd!=1||mode!=1)return PIN_E_BADF;
    if(n>saved.n-pos)n=saved.n-pos;
    memcpy(p,saved.bytes+pos,n);pos+=n;return n;
}
static int64_t write_file(int fd,const void *p,uint64_t n){
    if(fd!=2||mode!=2)return PIN_E_BADF;
    if(n>sizeof stage.bytes-pos)return PIN_E_NOSPC;
    memcpy(stage.bytes+pos,p,n);pos+=n;stage.n=pos;return n;
}
static int close_file(int fd){mode=0;return 0;}
static int sync_file(int fd){return 0;} // commit flushes the complete replacement
static int deny(uint32_t root,const char *path){return PIN_E_ACCES;}
static int utc(int64_t *us){
    int64_t s;
    int quality=ktls_plat_time(&s);
    *us=s*1000000;
    return quality;
}
static int set_time(int64_t us,int quality){return PIN_E_ACCES;}
static void pump(void){lan_poll(0);}
static const struct pin_abi shell_api={
    .size=sizeof shell_api,.time_us=pin_time_us,.time_utc=utc,.time_set_utc=set_time,.sys_yield=pump,
    .fs_stat=stat_file,.fs_open=open_file,.fs_close=close_file,.fs_read=read_file,.fs_write=write_file,
    .fs_sync=sync_file,.fs_rename=commit,.fs_remove=deny,.fs_mkdir=deny
};
void pc_settings_setup(void){
    load();
    __pin_abi=&shell_api;
}
