/* RAM-only U01 helper. The monitor checks the entire upload before entry.
 * No internal flash access. The signed cart dashboard separately supports SD banks. */
#include "board.h"
#include "out/provider.h"
#include "handheld/profile.h"
#ifdef DASH_INSTALL
#include "ff.h"
#include "diskio.h"
#define disk_read update_read
#define disk_write update_write
#define disk_ioctl update_ioctl
#else
#ifndef HOST
#include "card-cache.h"
#endif
#include "out/updatefat/ff.h"
#include "out/updatefat/diskio.h"
#endif
#include <string.h>
#define ACTIVE "PINSTANT.BIN"
#define BACKUP "PINBACK.BIN"
#define OFFSET 65536u
#define MAX_KERNEL (8u*1024*1024)
extern int soft_write(unsigned sector,const unsigned char *data);
static FATFS fs;
static FIL file;
static int enabled,io_failed;
static unsigned first,last;
static BYTE scratch[512],before[512],after[512],check[512];
static unsigned get32(const BYTE *p) {
    return p[0]|(p[1]<<8)|(p[2]<<16)|((unsigned)p[3]<<24);
}
static unsigned crc32(unsigned crc,const BYTE *p,unsigned n) {
    while (n--) {
        crc^=*p++;
        for (int i=0;i<8;i++) crc=(crc>>1)^((0u-(crc&1))&0xedb88320u);
    }
    return crc;
}
static int header_ok(const BYTE *p,unsigned n) {
    return n>=88 && n<=MAX_KERNEL+24 && !memcmp(p,"PS101ARM",8) &&
        get32(p+8)==n-24 && get32(p+16)==DEST && get32(p+20)==1 &&
        get32(p+60)==0x016f2818 && !get32(p+64) && get32(p+68)==n-24;
}
#ifndef DASH_INSTALL
DSTATUS disk_initialize(BYTE drive) {return drive ? STA_NOINIT : 0;}
DSTATUS disk_status(BYTE drive) {return disk_initialize(drive);}
#endif
DRESULT disk_ioctl(BYTE drive,BYTE cmd,void *p) {
    (void)p;
    return (!drive && cmd==CTRL_SYNC && !io_failed) ? RES_OK : RES_ERROR;
}
DRESULT disk_read(BYTE d,BYTE *p,LBA_t lba,UINT n) {
    if (d || !n || (lba==0 ? n!=1 : (lba<first || lba>=last || n>last-lba))) return RES_ERROR;
    while (n--) {
        feed();
        if (!sd_read(lba++,p)) {io_failed=1;return RES_ERROR;}
        p+=512;
    }
    return RES_OK;
}
DRESULT disk_write(BYTE d,const BYTE *p,LBA_t lba,UINT n) {
    /* Reject the MBR, partition boot records and writes outside this volume.
       FatFs may also update the FAT32 FSInfo sector at volbase+1. */
    if (d || !enabled || io_failed || !n || lba<=first || lba>=last ||
        n>last-lba || (lba<fs.fatbase && (lba!=first+1 || n!=1))) return RES_ERROR;
    while (n--) {
        feed();
        int verified=0;
        for(unsigned retry=0;retry<3;retry++){
            int sent=soft_write(lba,p);
            if(!sent)value(5,"WRITE TIMEOUT",lba);
            if(sd_read(lba,check)&&!memcmp(p,check,512)){verified=1;break;}
            value(5,"RETRY",lba);
            feed();
        }
        if (!verified) {
            value(5,"IO SECTOR",lba);
            io_failed=1;return RES_ERROR;
        }
        p+=512;lba++;
    }
    return RES_OK;
}
typedef struct {unsigned sector,offset,start,size,crc;} Entry;
/* 1 for a verified package, 0 for absent, -1 on any other condition. */
static int inspect(const char *path,Entry *e,const BYTE *expected,unsigned len) {
    FRESULT fr=f_open(&file,path,FA_READ);
    if (fr==FR_NO_FILE) return 0;
    if (fr!=FR_OK) return -1;
    e->sector=file.dir_sect;
    e->offset=file.dir_ptr-fs.win;
    e->start=file.obj.sclust;
    e->size=f_size(&file);
    if (e->sector<fs.database || e->sector>=last || e->offset>480 ||
        (e->offset&31) || e->start<2 || e->size<88 || e->size>MAX_KERNEL+24 ||
        (expected && len!=e->size)) return -1;
    unsigned crc=~0u;
    for (unsigned pos=0;pos<e->size;) {
        unsigned n=e->size-pos,got;
        if (n>512) n=512;
        if (f_read(&file,scratch,n,&got)!=FR_OK || got!=n ||
            (expected && memcmp(expected+pos,scratch,n))) return -1;
        if (!pos) {
            if (!header_ok(scratch,e->size)) return -1;
            e->crc=get32(scratch+12);
        }
        unsigned skip=pos ? 0 : 24;
        crc=crc32(crc,scratch+skip,n-skip);
        pos+=n;
    }
    return f_close(&file)==FR_OK && ~crc==e->crc ? 1 : -1;
}
static int match(const BYTE *p,const char *name,const Entry *e) {
    unsigned cluster=((get32(p+20)&65535)<<16)|(get32(p+26)&65535);
    return !memcmp(p,name,11) && !(p[11]&0x1f) && cluster==e->start && get32(p+28)==e->size;
}
static int mount_card(void) {
    return f_mount(&fs,"",1)==FR_OK && fs.fs_type==FS_FAT32 && fs.volbase==first &&
           fs.fatbase>first+1 && fs.database>fs.fatbase && fs.database<last && fs.n_fats==2;
}
#ifdef HOST
extern BYTE *pak,*engine;
#else
static const BYTE *const pak=(void*)PS101_PAK,*const engine=(void*)0x8a000000;
#endif
static int valid_ram(const BYTE *data,unsigned len,unsigned expected){
    unsigned crc=~0u;
    while(len){
        feed();
        unsigned n=len>8192?8192:len;
        crc=crc32(crc,data,n);len-=n;data+=n;
    }
    return ~crc==expected;
}
static int compare_asset(const char *name,const BYTE *data,unsigned len){
    FRESULT r=f_open(&file,name,FA_READ);
    if(r==FR_NO_FILE)return 0;
    if(r!=FR_OK||f_size(&file)>len)return -1;
    unsigned size=f_size(&file);
    if(size!=len&&(!size||(size&131071)))return -1;
    for(unsigned pos=0;pos<size;){
        unsigned n=size-pos>512?512:size-pos,got;
        if(f_read(&file,scratch,n,&got)!=FR_OK||got!=n||memcmp(data+pos,scratch,n))return -1;
        pos+=n;
        if(!(pos&262143))value(3,"READ",pos);
    }
    return f_close(&file)==FR_OK?(int)size:-1;
}
static int add_asset(const char *name,const BYTE *data,unsigned len,unsigned offset){
    line(2,name);
    /* A previous interrupted append can have allocated clusters after the
       last FSInfo flush. Recount before resuming so the next sync repairs
       the free-space hint as well as the file length. */
    if(offset){
        DWORD free_clusters;
        FATFS *vol;
        fs.free_clst=0xffffffffu;
        if(f_getfree("",&free_clusters,&vol)!=FR_OK||vol!=&fs||io_failed)return 0;
    }
    enabled=1;
    if(f_open(&file,name,(offset?FA_OPEN_EXISTING:FA_CREATE_NEW)|FA_WRITE)!=FR_OK)return 0;
    if(offset && (f_size(&file)!=offset||f_lseek(&file,offset)!=FR_OK||f_tell(&file)!=offset))return 0;
    value(4,"RESUME",offset);
    for(unsigned pos=offset;pos<len;){
        unsigned n=len-pos>8192?8192:len-pos,put;
        if(f_write(&file,data+pos,n,&put)!=FR_OK||put!=n||io_failed)return 0;
        pos+=n;
        if(!(pos&131071)){
            value(3,"WROTE",pos);
            if(f_sync(&file)!=FR_OK)return 0;
        }
    }
    if(f_close(&file)!=FR_OK||io_failed)return 0;
    enabled=0;
    return mount_card()&&compare_asset(name,data,len)==(int)len;
}
static int installed_assets(void) {
    /* The engine must match this build. The kernel rechecks the full PAK
       before starting Home. Kernel-only upgrades never open assets for write. */
    if(f_open(&file,"GLQUAKE.ARM",FA_READ)!=FR_OK||f_size(&file)!=ENGINE_SIZE)return 0;
    unsigned crc=~0u;
    for(unsigned pos=0;pos<ENGINE_SIZE;){
        unsigned n=ENGINE_SIZE-pos>512?512:ENGINE_SIZE-pos,got;
        if(f_read(&file,scratch,n,&got)!=FR_OK||got!=n)return 0;
        crc=crc32(crc,scratch,n);pos+=n;
    }
    return f_close(&file)==FR_OK && ~crc==ENGINE_CRC &&
           f_open(&file,"PAK0.PAK",FA_READ)==FR_OK && f_size(&file)==PS101_PAK_BYTES &&
           f_close(&file)==FR_OK && !io_failed;
}
static const char *install(const BYTE *plan,unsigned bytes) {
    enabled=io_failed=0;
    if (bytes<16 || memcmp(plan,"UP01",4)) return "PLAN";
    unsigned op=get32(plan+4),volume=get32(plan+8),oldcrc=get32(plan+12);
    const BYTE *pkg=plan+16;
    unsigned len=bytes-16;
    unsigned core_len=0,core_crc=0;
    if (op>3 || (!(op&1) && len)) return "MODE";
    if (op&1) {
        /* A PFS1 starter carries its exact companion name and size.
           The transfer appends the raw image after the starter package. */
        if(len>=88&&!memcmp(pkg+72,"PFS1",4)){
            core_len=get32(pkg+80);
            core_crc=get32(pkg+76);
            if(core_len<64||core_len>MAX_KERNEL||core_len>len-88)return "CORE LENGTH";
            len-=core_len;
            if(!valid_ram(pkg+len,core_len,core_crc))return "CORE CRC";
        }
        if (!header_ok(pkg,len)) return "HEADER";
        unsigned crc=~0u;
        for (unsigned pos=24;pos<len;) {
            feed();
            unsigned n=len-pos>4096 ? 4096 : len-pos;
            crc=crc32(crc,pkg+pos,n);
            pos+=n;
        }
        if (~crc!=get32(pkg+12)) return "PAYLOAD CRC";
    }
    if (!sd_read(0,scratch) || scratch[510]!=85 || scratch[511]!=170 ||
        (scratch[450]!=11 && scratch[450]!=12)) return "MBR";
    first=get32(scratch+454);
    unsigned count=get32(scratch+458);
    if (!first || count<65536 || count>0xffffffffu-first) return "BOUNDS";
    last=first+count;
    if (!sd_read(first,scratch) || scratch[11]!=0 || scratch[12]!=2 ||
        scratch[510]!=85 || scratch[511]!=170 || get32(scratch+32)>count ||
        (get32(scratch+40)&128)) return "BPB";
    unsigned serial=get32(scratch+67);
    value(2,"VOLUME",serial);
    value(3,"SECTORS",last);
    if ((op && serial!=volume) || !mount_card()) return "CARD";
    Entry old,stage,confirmed;
    if (inspect(ACTIVE,&old,0,0)!=1) return "CURRENT INVALID";
    value(4,"CURRENT",old.crc);
    value(6,"DIR",old.sector);
    value(7,"OFFSET",old.offset);
    value(8,"ROOT",fs.database+(fs.dirbase-2)*fs.csize);
    int exists=inspect(BACKUP,&stage,0,0);
    if (exists!=1) return "CHECK PINBACK.BIN";
    value(5,"BACKUP",stage.crc);
    if (old.start==stage.start || old.sector!=stage.sector) return "BACKUP LAYOUT";
    if (disk_read(0,before,old.sector,1)!=RES_OK ||
        !match(before+old.offset,"PINSTANTBIN",&old)) return "ROOT ENTRY";
    if (!match(before+stage.offset,"PINBACK BIN",&stage)) return "BACKUP ENTRY";
#ifndef HOST
    if(last!=0x00efff20||serial||old.sector!=0xf43||old.offset!=384)return "WRONG CARD";
#endif
    if(op==2){
        if(old.crc!=oldcrc||stage.crc!=0x55aeec9c||io_failed)return "BOOT PAIR";
        if(f_open(&file,"GLQUAKE.ARM",FA_READ)!=FR_OK||f_size(&file)!=ENGINE_SIZE||
           f_close(&file)!=FR_OK||f_open(&file,"PAK0.PAK",FA_READ)!=FR_OK||
           f_size(&file)!=PS101_PAK_BYTES||f_close(&file)!=FR_OK||io_failed)return "BOOT FILES";
        line(2,"BOOT PAIR VERIFIED");
        return 0;
    }
    if(op==1 && (old.crc!=0x55aeec9c || stage.crc!=0xdb98db08))
        return "WRONG VERSION";
    DWORD free_clusters;
    FATFS *vol;
    if(f_getfree("",&free_clusters,&vol)!=FR_OK||vol!=&fs)return "FREE SPACE";
    value(1,"FREE SECTORS",free_clusters*fs.csize);
    if(!op){
#if defined(SESSION) && !defined(HOST)
        /* Optional read-only recovery of the active starter, never the card contents. */
        if(oldcrc==0 && old.size<=32768){
            extern void (*session_put)(const char *);
            if(f_open(&file,ACTIVE,FA_READ)!=FR_OK)return "STARTER OPEN";
            for(unsigned i=0;i<old.size;){
                unsigned n=old.size-i,got;
                if(n>24)n=24;
                if(f_read(&file,scratch,n,&got)!=FR_OK||got!=n)return "STARTER READ";
                char s[50];s[0]='@';
                for(unsigned k=0;k<n*2;k++)
                    s[k+1]="0123456789abcdef"[(scratch[k/2]>>(k%2?0:4))&15];
                s[1+2*n]=0;session_put(s);feed();i+=n;
            }
            if(f_close(&file)!=FR_OK)return "STARTER CLOSE";
        }
#endif
        FRESULT a=f_open(&file,"GLQUAKE.ARM",FA_READ);
        if(a==FR_OK){value(2,"ENGINE SIZE",f_size(&file));f_close(&file);}
        else if(a!=FR_NO_FILE)return "ENGINE OPEN";
        FRESULT b=f_open(&file,"PAK0.PAK",FA_READ);
        if(b==FR_OK){value(3,"PAK SIZE",f_size(&file));f_close(&file);}
        else if(b!=FR_NO_FILE)return "PAK OPEN";
        line(2,"PROBE OK");return 0;
    }
    if(free_clusters*fs.csize<65536)return "INSUFFICIENT SPACE";
    if (oldcrc!=old.crc || io_failed) return "CURRENT CHANGED";
    if(op==3){
        if(!installed_assets())return "ASSET MISMATCH";
        line(2,"ENGINE VERIFIED");
        line(2,"PAK SIZE VERIFIED");
    }else{
        if(!valid_ram(engine,ENGINE_SIZE,ENGINE_CRC)||!valid_ram(pak,PS101_PAK_BYTES,0x74e3b084))
            return "RAM ASSET CRC";
        line(2,"RAM ASSETS VERIFIED");
        int arm=compare_asset("GLQUAKE.ARM",engine,ENGINE_SIZE);
        int game=compare_asset("PAK0.PAK",pak,PS101_PAK_BYTES);
        if(arm<0||game<0||io_failed)return "ASSET CONFLICT";
        if(arm!=ENGINE_SIZE&&!add_asset("GLQUAKE.ARM",engine,ENGINE_SIZE,arm))return "ENGINE FAILED";
        line(2,"ENGINE VERIFIED");
        if(game!=PS101_PAK_BYTES&&!add_asset("PAK0.PAK",pak,PS101_PAK_BYTES,game))return "PAK FAILED";
        line(2,"PAK VERIFIED");
    }
    if(core_len){
        char name[]="00000000.KRN";
        for(unsigned j=0;j<8;j++)name[j]="0123456789ABCDEF"[(core_crc>>(28-4*j))&15];
        int pos=compare_asset(name,pkg+len,core_len);
        if(pos<0||io_failed)return "CORE CONFLICT";
        if((unsigned)pos!=core_len&&!add_asset(name,pkg+len,core_len,pos))return "CORE WRITE";
        line(2,"CORE VERIFIED");
    }
    unsigned target=get32(pkg+12);
    if (old.crc==target && old.size==len) {
        if (inspect(ACTIVE,&confirmed,pkg,len)!=1) return "CRC COLLISION";
        line(3,"UNCHANGED");
        return 0;
    }
    if (stage.crc!=target || stage.size!=len) {
        line(2,"STAGING");
        enabled=1;
        FRESULT result=f_open(&file,BACKUP,FA_WRITE|FA_CREATE_ALWAYS);
        if (result!=FR_OK) {value(9,"OPEN RESULT",result);return "STAGE OPEN";}
        if (file.dir_sect!=old.sector) {value(9,"NEW DIR",file.dir_sect);return "STAGE LOCATION";}
        for (unsigned pos=0;pos<len;) {
            unsigned n=len-pos>4096 ? 4096 : len-pos,put;
            if (f_write(&file,pkg+pos,n,&put)!=FR_OK || put!=n || io_failed) return "STAGE WRITE";
            pos+=n;
            if (!(pos&32767)) value(3,"BYTES",pos);
        }
        if (f_sync(&file)!=FR_OK || f_close(&file)!=FR_OK || io_failed) return "STAGE SYNC";
        enabled=0;
    }
    if (!mount_card() || inspect(BACKUP,&stage,pkg,len)!=1 || old.sector!=stage.sector ||
        old.start==stage.start || old.offset==stage.offset || io_failed) return "STAGE VERIFY";
    line(2,"STAGE VERIFIED");
    if (disk_read(0,before,old.sector,1)!=RES_OK ||
        !match(before+old.offset,"PINSTANTBIN",&old) ||
        !match(before+stage.offset,"PINBACK BIN",&stage)) return "ROOT CHANGED";
    /* Switch the complete file metadata, keeping both short names in place.
       L04 never sees a missing name between two renames. */
    memcpy(after,before,512);
    memcpy(after+old.offset+11,before+stage.offset+11,21);
    memcpy(after+stage.offset+11,before+old.offset+11,21);
    enabled=1;
    if (disk_write(0,after,old.sector,1)!=RES_OK) return "COMMIT IO";
    enabled=0;
    if (!mount_card() || inspect(ACTIVE,&confirmed,pkg,len)!=1 ||
        inspect(BACKUP,&confirmed,0,0)!=1 || confirmed.crc!=old.crc ||
        confirmed.start!=old.start || io_failed) return "COMMIT CHECK";
    value(4,"PREVIOUS",old.crc);
    return 0;
}
#if !defined(HOST) && !defined(DASH_INSTALL)
void run(unsigned platform,unsigned outer_crc,unsigned size) {
    (void)platform;(void)outer_crc;
    display(0,"PINSTANT UPDATE");
    const BYTE *plan=(const BYTE *)(0x81000000u+OFFSET);
    const char *error=sd_init();
    card_fast();
    if (!error) error=size>=OFFSET+16 ? install(plan,size-OFFSET) : "SIZE";
    card_leave();
    if (error) {line(1,"UPDATE FAILED");line(2,error);return;}
    unsigned op=get32(plan+4);
    if (op&1) {
        value(3,"INSTALLED",get32(plan+28));
        line(1,"UPDATE VERIFIED");
    }
    if(op==2||op==3){
        line(2,"REBOOTING");
        feed();delay(1000000);
        REG(0x10007000)=(REG(0x10007000)&~0xc9u)|0x22000004;
        REG(0x10007024)|=2;
        __asm__ volatile("dsb sy" ::: "memory");
        REG(0x10007014)=0x1209;
        __asm__ volatile("dsb sy" ::: "memory");
        delay(1000000);
        line(2,"RESET FAILED");
    }
}
#endif
