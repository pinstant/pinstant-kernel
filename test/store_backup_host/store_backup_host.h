#ifndef STORE_BACKUP_HOST_H
#define STORE_BACKUP_HOST_H
#include <stddef.h>
#include "pin_abi.h"
#define SYS_DRV "1:"
#define st_log(...) ((void)0)
typedef unsigned UINT;
typedef unsigned FRESULT;
#define FR_OK 0
#define FR_NO_FILE 1
#define FR_NO_PATH 2
#define FR_EXIST 3
#define FR_DISK_ERR 4
#define AM_DIR 16
#define FA_READ 1
#define FA_WRITE 2
#define FA_CREATE_NEW 4
struct node {char path[300];unsigned char data[8192];unsigned size;int alive,dir;};
typedef struct {struct node *node;unsigned pos;} FIL;
typedef struct {uint64_t fsize;unsigned fattrib;char fname[256];} FILINFO;
FRESULT f_stat(const char *,FILINFO *);
FRESULT f_open(FIL *,const char *,unsigned);
FRESULT f_read(FIL *,void *,UINT,UINT *);
FRESULT f_write(FIL *,const void *,UINT,UINT *);
FRESULT f_sync(FIL *);
FRESULT f_close(FIL *);
FRESULT f_mkdir(const char *);
FRESULT f_unlink(const char *);
FRESULT f_rename(const char *,const char *);
int storage_fs_mounted(void);
int sysdrive_mounted(void);
uint32_t sysdrive_generation(void);
uint32_t sysdrive_write_lost(void);
int sysdrive_flush(uint32_t);
#endif
