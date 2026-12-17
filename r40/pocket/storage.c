// Read only, SDHC + MMC0 left in transfer state by the stock loader.
// No block writes, no controller clock or voltage changes.
#include "board.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>
#define MMC(off) REG(0x1c0f000u+(off))
#define INTR MMC(0x38)
#define STATUS MMC(0x3c)
static int ready;
static FATFS fs;
PARTITION VolToPart[FF_VOLUMES]={{0,2}};
static int read_sector(unsigned lba,unsigned char *b){
    if(lba>=15728640 || !(REPORT[11]&(1u<<8)) || !(MMC(4)&0x10000))return 0;
    uint32_t old=MMC(0),old_count=MMC(0x14),start=ticks();
    if((STATUS&0x600)||(old&0x20))return 0;
    MMC(0)=old|0x80000002u;
    while(MMC(0)&2)if(ticks()-start>240000)goto fail;
    INTR=~0u;MMC(0x10)=512;MMC(0x14)=512;MMC(0x1c)=lba;
    syncmem();
    MMC(0x18)=0x80002351u; // start, wait, data, CRC, response, CMD17
    for(int i=0;i<128;i++){
        while(STATUS&4)if((INTR&0xbfc2u)||ticks()-start>2400000)goto fail;
        uint32_t w=MMC(0x200);
        b[4*i]=w;b[4*i+1]=w>>8;b[4*i+2]=w>>16;b[4*i+3]=w>>24;
    }
    while((INTR&12)!=12)if((INTR&0xbfc2u)||ticks()-start>2400000)goto fail;
    if(INTR&0xbfc2)goto fail;
    REPORT[38]++;INTR=~0u;MMC(0)=old;MMC(0x14)=old_count;
    return 1;
fail:
    REPORT[39]=INTR;REPORT[40]=STATUS;REPORT[41]=lba;
    INTR=~0u;MMC(0)=old|2;MMC(0x14)=old_count;ready=0;
    return 0;
}
DSTATUS disk_status(BYTE d){return d||!ready?STA_NOINIT:STA_PROTECT;}
DSTATUS disk_initialize(BYTE d){return disk_status(d);}
DRESULT disk_read(BYTE d,BYTE *b,LBA_t lba,UINT count){
    if(d||!ready||!count||count>15728640||lba>15728640-count)return RES_PARERR;
    for(unsigned i=0;i<count;i++)if(!read_sector(lba+i,b+i*512))return RES_ERROR;
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d,BYTE c,void *b){return RES_PARERR;}
int storage_init(void){
    unsigned char m[512];
    if(!read_sector(0,m)||m[510]!=85||m[511]!=170||m[466]!=12)return 0;
    ready=1;REPORT[35]=1;
    FRESULT ok=f_mount(&fs,"0:",1);REPORT[36]=ok;
    if(ok!=FR_OK)return 0;
    REPORT[35]=2;memcpy((void*)&REPORT[51],m+474,4);
    // FAT32 cached free cluster count, when the volume maintains one.
    unsigned char sector[512];
    if(fs.fs_type==FS_FAT32 && read_sector(fs.volbase,sector)){
        unsigned offset=sector[48]+256u*sector[49];
        if(offset && offset<fs.fatbase-fs.volbase && read_sector(fs.volbase+offset,sector)){
            unsigned n;memcpy(&n,sector+488,4);
            if(!memcmp(sector,"RRaA",4)&&!memcmp(sector+484,"rrAa",4)&&n<=fs.n_fatent-2)
                REPORT[80]=n*fs.csize;
        }
    }
    FILINFO fi;
    if(f_stat("0:/pinstant/pinstant-gpu",&fi)==FR_OK)REPORT[37]=fi.fsize;
    return 1;
}
