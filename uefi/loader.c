// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher and base image are immutable during a LAN deployment.
// Trial images live only in RAM. Persist to the other slot after confirmation.
#include "pcboot.h"
#include <efilib.h>
#include "../src/lib/sha256.h"

static struct pc_boot boot;
static EFI_FILE_HANDLE root;
static uint8_t *trial;
static uint32_t trial_size;
static int active=-1, newest=-1;
static uint32_t generation, seq[2];
static CHAR16 *base_path=L"\\EFI\\PINSTANT\\BASE.EFI";
static CHAR16 *paths[]={L"\\EFI\\PINSTANT\\A.PIN", L"\\EFI\\PINSTANT\\B.PIN"};

struct record {
    uint64_t magic;
    uint32_t size, seq;
    uint8_t hash[32];
    uint8_t check[32];
};
static int read_exact(EFI_FILE_HANDLE f,void *p,UINTN count){
    UINTN n=count;
    return !EFI_ERROR(f->Read(f,&n,p)) && n==count;
}
static int write_exact(EFI_FILE_HANDLE f,const void *p,UINTN count){
    UINTN n=count;
    return !EFI_ERROR(f->Write(f,&n,(void*)p)) && n==count;
}
static int equal(const uint8_t *a,const uint8_t *b){
    for(int i=0;i<32;i++)if(a[i]!=b[i])return 0;
    return 1;
}
static int header(EFI_FILE_HANDLE f,struct record *r){
    uint8_t check[32];
    if(!read_exact(f,r,sizeof *r)||r->magic!=PC_BOOT_MAGIC||
       !r->seq||r->size<4096||r->size>PC_MAX_IMAGE)return 0;
    sha256(r,sizeof *r-32,check);
    return equal(check,r->check);
}
static uint32_t sequence(int i){
    EFI_FILE_HANDLE f;
    struct record r;
    if(EFI_ERROR(root->Open(root,&f,paths[i],EFI_FILE_MODE_READ,0)))return 0;
    uint32_t seq=header(f,&r)?r.seq:0;
    f->Close(f);
    return seq;
}
static void *load(int slot,uint32_t *size,uint8_t hash[32]){
    EFI_FILE_HANDLE f;
    struct record r={0};
    void *p=NULL;
    if(EFI_ERROR(root->Open(root,&f,slot<0?base_path:paths[slot],EFI_FILE_MODE_READ,0)))return NULL;
    if(slot<0){
        EFI_FILE_INFO *info=LibFileInfo(f);
        if(info && info->FileSize>=4096 && info->FileSize<=PC_MAX_IMAGE)r.size=info->FileSize;
        if(info)FreePool(info);
        if(!r.size)goto done;
    }else if(!header(f,&r))goto done;
    p=AllocatePool(r.size);
    if(!p)goto done;
    if(!read_exact(f,p,r.size))goto fail;
    sha256(p,r.size,hash);
    if(slot>=0 && !equal(hash,r.hash))goto fail;
    *size=r.size;
    goto done;
fail:
    FreePool(p);
    p=NULL;
done:
    f->Close(f);
    return p;
}
static int confirm(void){
    if(!boot.ready||!boot.trial||!trial||generation==UINT32_MAX)return 0;
    int slot=(active<0?newest:active)==0?1:0;
    EFI_FILE_HANDLE f;
    struct record blank={0}, r={.magic=PC_BOOT_MAGIC,.size=trial_size,.seq=generation+1};
    sha256(trial,trial_size,r.hash);
    if(!equal(r.hash,boot.hash))return 0;
    sha256(&r,sizeof r-32,r.check);
    if(EFI_ERROR(root->Open(root,&f,paths[slot],
            EFI_FILE_MODE_READ|EFI_FILE_MODE_WRITE|EFI_FILE_MODE_CREATE,0)))return 0;
    // Invalid header first. Only expose the new generation after flushing all data.
    int ok=write_exact(f,&blank,sizeof blank)&&write_exact(f,trial,trial_size)&&
        !EFI_ERROR(f->Flush(f))&&!EFI_ERROR(f->SetPosition(f,0))&&
        write_exact(f,&r,sizeof r)&&!EFI_ERROR(f->Flush(f));
    if(EFI_ERROR(f->Close(f))||!ok)return 0;
    uint32_t n=0;
    uint8_t digest[32];
    void *copy=load(slot,&n,digest);
    if(copy)FreePool(copy);
    if(!copy||n!=trial_size||!equal(digest,boot.hash))return 0;
    active=newest=slot;
    seq[slot]=generation=boot.generation=r.seq;
    boot.trial=0;
    return 1;
}

static EFI_STATUS start(EFI_HANDLE parent,void *data,uint32_t len){
    EFI_HANDLE child;
    EFI_DEVICE_PATH *path=FileDevicePath(boot.device,base_path);
    if(!path)return EFI_OUT_OF_RESOURCES;
    EFI_STATUS rc=BS->LoadImage(FALSE,parent,path,data,len,&child);
    FreePool(path);
    if(EFI_ERROR(rc))return rc;
    EFI_LOADED_IMAGE *info;
    rc=BS->HandleProtocol(child,&LoadedImageProtocol,(void **)&info);
    if(EFI_ERROR(rc)){BS->UnloadImage(child);return rc;}
    info->LoadOptions=&boot;
    info->LoadOptionsSize=sizeof boot;
    BS->SetWatchdogTimer(90,0,0,NULL);
    rc=BS->StartImage(child,NULL,NULL);
    BS->SetWatchdogTimer(0,0,0,NULL);
    return rc;
}
static int recovery(void){
    Print(L"Pinstant PC   F9 for the original build\r\n");
    for(int i=0;i<120;i++){
        EFI_INPUT_KEY k;
        if(!EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn,&k))&&k.ScanCode==SCAN_F9)return 1;
        BS->Stall(10000);
    }
    return 0;
}
EFI_STATUS efi_main(EFI_HANDLE parent,EFI_SYSTEM_TABLE *table){
    InitializeLib(parent,table);
    EFI_LOADED_IMAGE *info;
    if(EFI_ERROR(BS->HandleProtocol(parent,&LoadedImageProtocol,(void **)&info)))return EFI_NOT_FOUND;
    boot.magic=PC_BOOT_MAGIC;
    boot.confirm=confirm;
    boot.device=info->DeviceHandle;
    root=LibOpenRoot(boot.device);
    if(!root)return EFI_NOT_FOUND;
    seq[0]=sequence(0);seq[1]=sequence(1);
    generation=seq[0]>seq[1]?seq[0]:seq[1];
    int preferred=seq[1]>seq[0];
    if(generation)newest=preferred;
    if(generation && !recovery())active=preferred;
    EFI_STATUS rc=EFI_NOT_FOUND;
    for(;;){
        boot.ready=boot.revert=0;
        boot.next=NULL;
        boot.next_size=0;
        boot.trial=trial!=NULL;
        boot.generation=active>=0?seq[active]:0;
        uint32_t size=trial_size;
        void *data=trial;
        if(!trial)data=load(active,&size,boot.hash);
        else sha256(data,size,boot.hash);
        rc=data?start(parent,data,size):EFI_LOAD_ERROR;
        if(data)FreePool(data);
        int was_trial=trial!=NULL;
        trial=NULL;
        if(boot.next){
            if(!boot.next_size||boot.next_size>PC_MAX_IMAGE){FreePool(boot.next);continue;}
            uint8_t check[32];
            sha256(boot.next,boot.next_size,check);
            if(equal(check,boot.next_hash)){
                trial=boot.next;
                trial_size=boot.next_size;
            }else FreePool(boot.next);
            continue;
        }
        if(boot.revert && was_trial)continue;
        if(!EFI_ERROR(rc)&&boot.ready)break;
        if(was_trial)continue;
        if(active<0)break;
        active=(active==preferred&&seq[1-preferred])?1-preferred:-1;
    }
    root->Close(root);
    return rc;
}
