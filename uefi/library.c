// SPDX-License-Identifier: GPL-2.0-or-later
// Only access the volume that supplied BOOTX64.EFI.
#include <efi.h>
#include "pocket.h"
#include "cart.h"

static EFI_FILE_HANDLE volume;
EFI_FILE_HANDLE pc_boot_volume(void){return volume;}
static struct {
    char name[128];
    unsigned format, length;
} games[100];
static int count;
static const char *extensions[]={"nes","gb","gbc","a26"};
static const char *labels[]={"NES","Game Boy","Game Boy Color","Atari 2600"};
static CHAR16 *dirs[]={L"\\roms\\nes",L"\\roms\\gb",L"\\roms\\gbc",L"\\roms\\a26"};
static void *rom;

int open_library(EFI_HANDLE image, EFI_BOOT_SERVICES *bs){
    EFI_GUID loaded=EFI_LOADED_IMAGE_PROTOCOL_GUID, fs=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *app;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *disk;
    if(EFI_ERROR(bs->HandleProtocol(image,&loaded,(void **)&app)) ||
       EFI_ERROR(bs->HandleProtocol(app->DeviceHandle,&fs,(void **)&disk)))return 0;
    return !EFI_ERROR(disk->OpenVolume(disk,&volume));
}
void library_close(void){ free(rom);rom=NULL; }
void close_library(void){
    library_close();
    if(volume)volume->Close(volume);
}

static void discover(unsigned kind){
    EFI_FILE_HANDLE dir;
    if(EFI_ERROR(volume->Open(volume,&dir,dirs[kind],EFI_FILE_MODE_READ,0)))return;
    while(count<100){
        UINT64 data[128];
        EFI_FILE_INFO *info=(void *)data;
        UINTN n=sizeof data;
        if(EFI_ERROR(dir->Read(dir,&n,info))||n<SIZE_OF_EFI_FILE_INFO+2)break;
        if((info->Attribute&(EFI_FILE_DIRECTORY|EFI_FILE_HIDDEN|EFI_FILE_SYSTEM)) ||
           info->FileSize<(kind==3?1024:16400)||info->FileSize>8u*1024*1024)continue;
        char name[128];
        unsigned j=0;
        for(;j<sizeof name && SIZE_OF_EFI_FILE_INFO+2*j+2<=n;j++){
            CHAR16 c=info->FileName[j];
            if(!c||c<32||c>126||c=='/'||c=='\\'||c==':')break;
            name[j]=(char)c;
        }
        if(!j||j>=sizeof name||SIZE_OF_EFI_FILE_INFO+2*j+2>n||info->FileName[j]||name[0]=='.')continue;
        name[j]=0;
        char *dot=strrchr(name,'.');
        if(!dot||strcasecmp(dot+1,extensions[kind])||!strcasecmp(name,"Starline.nes"))continue;
        int index=count++;
        while(index>1&&strcasecmp(games[index-1].name,name)>0){
            games[index]=games[index-1];index--;
        }
        strcpy(games[index].name,name);
        games[index].format=kind;
        games[index].length=(unsigned)info->FileSize;
    }
    dir->Close(dir);
}

int library_scan(void){
    count=1;
    strcpy(games[0].name,"Starline");
    if(volume)for(unsigned i=0;i<4;i++)discover(i);
    REPORT[42]=count;
    return count;
}
const char *library_name(int i){return games[i].name;}
const char *library_title(int i){
    const char *name=games[i].name;
    if(strncmp(name,"org.pinstant.",13))return NULL;
    const char *dot=strchr(name+13,'.');
    return dot && strchr(dot+1,'.') ? dot+1 : NULL;
}
const char *library_format(int i){return extensions[games[i].format];}
const char *library_label(int i){return labels[games[i].format];}

const void *library_open(int i,unsigned *size){
    library_close();
    if(i<0||i>=count)return NULL;
    if(!i){*size=sizeof cart;return cart;}
    CHAR16 path[160];
    unsigned j=0;
    const CHAR16 *dir=dirs[games[i].format];
    while(*dir)path[j++]=*dir++;
    path[j++]='\\';
    for(const char *s=games[i].name;*s;s++)path[j++]=*s;
    path[j]=0;
    EFI_FILE_HANDLE file;
    if(EFI_ERROR(volume->Open(volume,&file,path,EFI_FILE_MODE_READ,0)))return NULL;
    UINTN n=games[i].length;
    rom=malloc(n);
    if(!rom||EFI_ERROR(file->Read(file,&n,rom))||n!=games[i].length)library_close();
    file->Close(file);
    if(rom)*size=(unsigned)n;
    return rom;
}

#ifdef PIN_DASH_CARTS
#include <pinstant/pin_abi.h>
#include <pinstant/pin_shell.h>
#include "../cart/ui_scale.h"
int bank_open(int writing){return volume!=NULL;}
void bank_close(void){}
static EFI_STATUS bank_status;
static EFI_FILE_HANDLE bank_file(const char *name,int write){
    CHAR16 path[16]={0};
    for(int i=0;name[i];i++)path[i]=name[i];
    EFI_FILE_HANDLE f;
    UINT64 mode=EFI_FILE_MODE_READ;
    if(write)mode|=EFI_FILE_MODE_WRITE|EFI_FILE_MODE_CREATE;
    bank_status=volume->Open(volume,&f,path,mode,0);
    return EFI_ERROR(bank_status)?NULL:f;
}
/* Existing UEFI banks can retain padding from a longer prior write. */
int full_assets(const char *name,void *p,unsigned bytes){
    EFI_FILE_HANDLE f=bank_file(name,0);
    if(!f)return 0;
    UINTN n=bytes;
    int ok=!EFI_ERROR(f->Read(f,&n,p))&&n==bytes;
    f->Close(f);
    return ok;
}
int cart_bank_size(const char *name){
    EFI_FILE_HANDLE f=bank_file(name,0);
    if(!f)return -1;
    uint32_t header[12];UINTN n=sizeof header;
    int ok=!EFI_ERROR(f->Read(f,&n,header))&&n==sizeof header;
    f->Close(f);
    return ok&&header[11]<=PCART_MAX?(int)header[11]+48:-1;
}
int bank_read(const char *name,void *dst,unsigned size){
    EFI_FILE_HANDLE f=bank_file(name,0);
    if(!f)return bank_status==EFI_NOT_FOUND?0:-1;
    UINTN n=size;
    if(EFI_ERROR(f->Read(f,&n,dst)))n=0;
    f->Close(f);
    if(!strcmp(name,scale_path))return scale_record(dst,n)?(int)n:-1;
    if(n<48)return -1;
    if(!memcmp((uint8_t*)dst+32,"PSV1",4))return (int)n;
    uint32_t len;memcpy(&len,(uint8_t*)dst+44,4);
    return len<=n-48?len+48:-1;
}
int bank_write(const char *name,const void *src,unsigned size){
    EFI_FILE_HANDLE f=bank_file(name,1);
    if(!f)return 0;
    uint8_t prefix[80];UINTN n=sizeof prefix;
    int ok=!EFI_ERROR(f->Read(f,&n,prefix))&&
        (!strcmp(name,scale_path)?scale_record(src,size)&&(!n||scale_record(prefix,n)):
         !n||bank_owner(prefix,n,src,size));
    n=size;
    ok=ok&&!EFI_ERROR(f->SetPosition(f,0))&&!EFI_ERROR(f->Write(f,&n,(void*)src))&&
        n==size&&!EFI_ERROR(f->Flush(f));
    f->Close(f);
    return ok;
}
int module_scan(void){return shelf_count();}
int module_find(const char *id){return shelf_find(id);}
int module_info(int i,struct pin_app_info *a){
    const struct cart_meta *m=shelf_get(i);
    if(!m)return -1;
    CART_INFO(a,m);
    strcpy(a->type,"game");strcpy(a->engine_name,"Pinstant");
    return 0;
}
int module_launch(int i){return shelf_play(i);}
#else
int module_scan(void){return 0;}
int module_find(const char *id){return -1;}
int module_info(int i,struct pin_app_info *a){return -1;}
int module_launch(int i){return -1;}
#endif
int cartridge_play(int i,unsigned limit){return 0;}
