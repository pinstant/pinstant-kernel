// Real FatFs, inherited locks, USB arbitration and a reentrant busy hook.
// No devices: a RAM disk and two threads play network core 0 / foreground 1.
// GPL-2.0-or-later.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>
#include "spin.h"
#include "subsystem_guard.h"
#include "net_guard.h"
#include "ff.h"
#include "diskio.h"
#define SECTORS 131072u
static unsigned char *disk;
static volatile int failed;
static uint32_t hooks;
static _Thread_local int in_hook;
PARTITION VolToPart[FF_VOLUMES]={{0,0}};
DWORD get_fattime(void) { return 0; }
DSTATUS disk_status(BYTE p) { return p ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE p) { return disk_status(p); }
DRESULT disk_read(BYTE p,BYTE *b,LBA_t s,UINT n)
{
    if (p || s>=SECTORS || n>SECTORS-s) return RES_PARERR;
    if (!spin_held_by_me(L_FS)) failed=1;
    USB_GUARD; memcpy(b,disk+(size_t)s*512,(size_t)n*512); return RES_OK;
}
DRESULT disk_write(BYTE p,const BYTE *b,LBA_t s,UINT n)
{
    if (p || s>=SECTORS || n>SECTORS-s) return RES_PARERR;
    if (!spin_held_by_me(L_FS)) failed=1;
    USB_GUARD; memcpy(disk+(size_t)s*512,b,(size_t)n*512); return RES_OK;
}
DRESULT disk_ioctl(BYTE p,BYTE c,void *v)
{
    if (p) return RES_PARERR;
    if (c==CTRL_SYNC) return RES_OK;
    if (c==GET_SECTOR_COUNT) { *(LBA_t*)v=SECTORS; return RES_OK; }
    if (c==GET_SECTOR_SIZE) { *(WORD*)v=512; return RES_OK; }
    if (c==GET_BLOCK_SIZE) { *(DWORD*)v=1; return RES_OK; }
    return RES_PARERR;
}
void st_busy_tick(void)
{
    if (in_hook) return;
    if (spin_held_by_me(L_FS) || spin_held_by_me(L_USB) || spin_held_by_me(L_NET)) failed=1;
    in_hook=1;
    { NET_GUARD; FILINFO fi; f_stat("0:/worker0.bin",&fi); } // legacy GUI callback polls net and reads a file
    hooks++; in_hook=0;
}
static void *worker(void *arg)
{
    unsigned core=(unsigned)(uintptr_t)arg; spin_host_core=core;
    char path[24]; snprintf(path,sizeof path,"0:/worker%u.bin",core);
    unsigned char out[4096],in[4096]; memset(out,core+1,sizeof out);
    for (int i=0;i<600;i++) {
        { USB_GUARD; } // foreground input uses the controller between disk slices
        int held=core==0 ? net_guard_take() : 0;
        FIL f; UINT n;
        if (f_open(&f,path,FA_WRITE|FA_CREATE_ALWAYS)!=FR_OK ||
            f_write(&f,out,sizeof out,&n)!=FR_OK || n!=sizeof out ||
            f_sync(&f)!=FR_OK || f_close(&f)!=FR_OK) failed=1;
        if (f_open(&f,path,FA_READ)!=FR_OK || f_read(&f,in,sizeof in,&n)!=FR_OK ||
            n!=sizeof in || memcmp(in,out,sizeof in) || f_close(&f)!=FR_OK) failed=1;
        net_guard_drop(&held);
    }
    return NULL;
}
int main(void)
{
    disk=calloc(SECTORS,512); if (!disk) return 1;
    spin_host_core=0; spin_go_live();
    FATFS fs; unsigned char work[4096]; MKFS_PARM p={.fmt=FM_ANY};
    if (f_mkfs("0:",&p,work,sizeof work)!=FR_OK || f_mount(&fs,"0:",1)!=FR_OK) return 2;
    pthread_t a,b; pthread_create(&a,NULL,worker,(void*)0); pthread_create(&b,NULL,worker,(void*)1);
    pthread_join(a,NULL); pthread_join(b,NULL);
    printf("network/FatFs/USB: 1200 write/sync/read cycles, %u unlocked busy hooks, %u lock violations\n",hooks,spin_violations);
    free(disk); return failed || spin_violations || !hooks;
}
