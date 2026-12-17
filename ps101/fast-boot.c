/* L04 reads only this small starter. The matched ARM image stays on
 * FAT32 under its CRC so a new build cannot invalidate the backup. */
#include "board.h"
#include "card-cache.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>
static FATFS fs;
static FIL file;
static int virt;
DSTATUS disk_initialize(BYTE d){return d?STA_NOINIT:0;}
DSTATUS disk_status(BYTE d){return disk_initialize(d);}
DRESULT disk_read(BYTE d,BYTE *dst,LBA_t lba,UINT count){
    if(d||!count)return RES_ERROR;
    while(count--){
        feed();
        if(virt){
            if(lba>=92160)return RES_ERROR;
            memcpy(dst,(void*)(0x48000000+lba*512),512);
        }else if(!fast_read(lba,dst))return RES_ERROR;
        lba++;
        dst+=512;
    }
    return RES_OK;
}
static unsigned checksum(const unsigned char *p,unsigned n) {
    unsigned crc=~0u;
    for(unsigned i=0;i<n;i++){
        if(!(i&65535))feed();
        crc^=p[i];
        for(int bit=0;bit<8;bit++)crc=(crc>>1)^((0u-(crc&1))&0xedb88320u);
    }
    return ~crc;
}
static void fail(const char *s){
    line(2,s);
    line(3,CORE_NAME);
    heartbeat();
}
void run(unsigned platform) {
    virt=platform==QEMU_ID;
    if(!virt){
        card_fast();
        REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    }
    display(virt,"PINSTANT / FAST SD");
    if(!virt){
        const char *error=fast_init();
        if(error)fail(error);
    }
    if(f_mount(&fs,"",1)!=FR_OK || fs.fs_type!=FS_FAT32 ||
       f_open(&file,CORE_NAME,FA_READ)!=FR_OK || f_size(&file)!=CORE_BYTES)
        fail("CHECK KERNEL");
    line(2,"LOADING HOME");
    UINT got;
    if(f_read(&file,(void*)DEST,CORE_BYTES,&got)!=FR_OK ||
       got!=CORE_BYTES || f_close(&file)!=FR_OK)fail("READ FAILED");
    if(checksum((void*)DEST,CORE_BYTES)!=CORE_CRC)fail("KERNEL CRC");
    if(!virt){fast_stop();card_leave();}
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
    ((void (*)(unsigned,unsigned,unsigned,unsigned))DEST)(platform,CORE_CRC,CORE_BYTES,0);
    fail("RETURNED");
}
