/* Read-only U01 check before deploying a new reader. */
#include "board.h"
#include "card-cache.h"
#include "ff.h"
#include "diskio.h"
#include "handheld/profile.h"
#include "out/provider.h"
static FATFS fs;
static FIL f;
static unsigned char buf[4096];
static unsigned table[256];
#define TIMER REG(0x10008028)
DSTATUS disk_initialize(BYTE d){return d?STA_NOINIT:0;}
DSTATUS disk_status(BYTE d){return disk_initialize(d);}
DRESULT disk_read(BYTE d,BYTE *p,LBA_t lba,UINT n){
    if(d||!n)return RES_ERROR;
    while(n--){feed();if(!fast_read(lba++,p))return RES_ERROR;p+=512;}
    return RES_OK;
}
static int file_crc(const char *path,unsigned len,unsigned expected) {
    line(3,path);
    if(f_open(&f,path,FA_READ)!=FR_OK||f_size(&f)!=len)return 0;
    unsigned t=TIMER,sum=~0u;
    for(unsigned pos=0;pos<len;){
        unsigned n=len-pos,got;
        if(n>sizeof buf)n=sizeof buf;
        if(f_read(&f,buf,n,&got)!=FR_OK||got!=n)return 0;
        for(unsigned i=0;i<got;i++)sum=table[(sum^buf[i])&255]^(sum>>8);
        pos+=n;
        if(!(pos&0x3fffff))value(4,"BYTES",pos);
    }
    value(4,"TICKS",TIMER-t);
    value(5,"CRC",~sum);
    return ~sum==expected && f_close(&f)==FR_OK;
}
void run(void){
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    card_fast();
    for(unsigned i=0;i<256;i++){
        unsigned n=i;
        for(int j=0;j<8;j++)n=(n>>1)^((0u-(n&1))&0xedb88320u);
        table[i]=n;
    }
    const char *error=fast_init();
    if(error)line(3,error);
    else if(f_mount(&fs,"",1)==FR_OK &&
            file_crc("GLQUAKE.ARM",ENGINE_SIZE,ENGINE_CRC)&&
            file_crc("PAK0.PAK",PS101_PAK_BYTES,0x74e3b084))line(2,"ASSETS OK");
    else line(2,"CHECK FAILED");
    fast_stop();
    card_leave();
}
