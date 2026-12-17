#include "board.h"
#include "profile.h"
#include "provider.h"
#include "services.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>
#include <stdio.h>
extern void input_frame(unsigned);
extern void debug_line(const char *);
extern unsigned held_buttons(void);
static FATFS fs;
static FIL f;
#ifdef PIN_DASH_CARTS
extern int updating;
DRESULT update_read(BYTE,BYTE *,LBA_t,UINT);
DRESULT update_write(BYTE,const BYTE *,LBA_t,UINT);
DRESULT update_ioctl(BYTE,BYTE,void *);
#include "carts.h"
#endif
DSTATUS disk_initialize(BYTE d){return d?STA_NOINIT:0;}
DSTATUS disk_status(BYTE d){return disk_initialize(d);}
DRESULT disk_read(BYTE d,BYTE *dst,LBA_t sector,UINT n) {
#ifdef PIN_DASH_CARTS
    if(updating)return update_read(d,dst,sector,n);
#endif
    if(d || !n) return RES_ERROR;
    while(n--) {
        feed();
        if(!fast_read(sector++,dst)) return RES_ERROR;
        dst+=512;
    }
    return RES_OK;
}
static int load_files(void) {
    const char *err=fast_init();
    if(err){line(2,err);return 0;}
    unsigned count;
    if(f_mount(&fs,"",1)!=FR_OK || f_open(&f,"GLQUAKE.ARM",FA_READ)!=FR_OK ||
        f_size(&f)!=ENGINE_SIZE || f_read(&f,(void*)ENGINE_BASE,ENGINE_SIZE,&count)!=FR_OK ||
        count!=ENGINE_SIZE){line(2,"CHECK GLQUAKE.ARM");return 0;}
    f_close(&f);
    if(f_open(&f,"PAK0.PAK",FA_READ)!=FR_OK ||
       f_size(&f)!=PS101_PAK_BYTES) {line(2,"CHECK PAK0.PAK");return 0;}
    unsigned pos=0;
    while(pos<PS101_PAK_BYTES) {
        unsigned n=PS101_PAK_BYTES-pos,got;
        if(n>32768)n=32768;
        input_frame(0);
        if(held_buttons()&32){line(2,"CANCELLED");return 0;}
        if(!(pos&0x3ffff)){
            char progress[40];
            snprintf(progress,sizeof progress,"LOADING QUAKE  %u%%",pos*100u/PS101_PAK_BYTES);
            line(3,progress);
        }
        if(f_read(&f,(void*)(PS101_PAK+pos),n,&got)!=FR_OK || got!=n){line(2,"PAK READ ERROR");return 0;}
        pos+=n;
    }
    f_close(&f);
    return 1;
}
int load_pak(void) {
    memset((void*)PS101_FB,0,PS101_PITCH*480);
    line(0,"PINSTANT / QUAKE");
    debug_line("LOADING SD");
    int ok=load_files();
    f_mount(NULL,"",0);
    fast_stop();
    return ok;
}
