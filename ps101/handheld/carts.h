/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included by card.c. Quake continues to use the fast, read-only MSDC path.
 * Use verified software SD transactions only for the dedicated cart banks. */
#include "../../cart/shelf.h"
extern int soft_write(unsigned,const unsigned char *);
static int writing,failed;
int cart_fullscreen;
static unsigned part,end;
static BYTE check[512];
static unsigned le32(const BYTE *p){
    return p[0]|p[1]<<8|p[2]<<16|(unsigned)p[3]<<24;
}
DRESULT disk_ioctl(BYTE d,BYTE cmd,void *p){
    if(updating)return update_ioctl(d,cmd,p);
    return !d&&cmd==CTRL_SYNC&&!failed?RES_OK:RES_ERROR;
}
DRESULT disk_write(BYTE d,const BYTE *src,LBA_t lba,UINT n){
    if(updating)return update_write(d,src,lba,n);
    if(d||!writing||failed||!n||lba<=part||lba>=end||n>end-lba||
       (lba<fs.fatbase&&(lba!=part+1||n!=1)))return RES_ERROR;
    for(;n;n--,lba++,src+=512){
        int ok=0;
        for(int retry=0;retry<3;retry++){
            feed();
            soft_write(lba,src);
            if(sd_read(lba,check)&&!memcmp(check,src,512)){ok=1;break;}
        }
        if(!ok){failed=1;return RES_ERROR;}
    }
    return RES_OK;
}
void bank_close(void){
    writing=0;
    f_mount(NULL,"",0);
    fast_stop();
}
int bank_open(int write){
    writing=failed=0;
    cart_fullscreen=1;
    fast_stop();
    if((write?sd_init():fast_init())||!fast_read(0,check)||check[510]!=85||check[511]!=170||
       (check[450]!=11&&check[450]!=12)){fast_stop();return 0;}
    part=le32(check+454);
    unsigned count=le32(check+458);
    if(!part||count<65536||count>0xffffffffu-part){fast_stop();return 0;}
    end=part+count;
    if(!fast_read(part,check)||check[11]||check[12]!=2||check[510]!=85||check[511]!=170||
       le32(check+32)>count||(check[40]&128)){fast_stop();return 0;}
    /* Same spare card guard as the original kernel installer. */
    if(write&&(end!=0x00efff20||le32(check+67)))return 0;
    if(f_mount(&fs,"",1)!=FR_OK||fs.fs_type!=FS_FAT32||fs.volbase!=part||
       fs.fatbase<=part+1||fs.database<=fs.fatbase||fs.database>=end||fs.n_fats!=2){
        bank_close();return 0;
    }
    writing=write;
    return 1;
}
int cart_bank_size(const char *path){
    if(f_open(&f,path,FA_READ)!=FR_OK)return -1;
    unsigned n=f_size(&f);
    f_close(&f);
    return n<=BANK_MAX?(int)n:-1;
}
int bank_read(const char *path,void *data,unsigned capacity){
    FRESULT r=f_open(&f,path,FA_READ);
    if(r!=FR_OK)return r==FR_NO_FILE?0:-1;
    unsigned n=0;
    int ok=f_size(&f)<=capacity&&f_read(&f,data,capacity,&n)==FR_OK;
    f_close(&f);
    return ok&&n?(int)n:-1;
}
#include "../../cart/ui_scale.h"
int bank_write(const char *path,const void *data,unsigned size){
    if(!writing)return 0;
    FRESULT r=f_open(&f,path,FA_READ);
    if(r==FR_OK){
        BYTE prefix[80];unsigned n;
        int owned=f_read(&f,prefix,sizeof prefix,&n)==FR_OK&&
            (!strcmp(path,scale_path)?scale_record(prefix,n)&&scale_record(data,size):
             bank_owner(prefix,n,data,size));
        f_close(&f);
        if(!owned)return 0;
    }else if(r!=FR_NO_FILE)return 0;
    if(f_open(&f,path,FA_WRITE|FA_CREATE_ALWAYS)!=FR_OK)return 0;
    unsigned n;
    int ok=f_write(&f,data,size,&n)==FR_OK&&n==size;
    return f_close(&f)==FR_OK&&ok&&!failed;
}
unsigned cart_clock_us(void){
    static unsigned before,elapsed;
    unsigned now=REG(0x10008028);
    elapsed+=(now-before)/13;before=now;
    return elapsed;
}
unsigned cart_keys(void){
    input_frame(0);
    unsigned k=held_buttons();
    return (k&0x300)==0x300?32:k;
}
void cart_sync(uint8_t *p,unsigned n){
    for(unsigned i=0;i<n;i+=32)
        __asm__ volatile("mcr p15,0,%0,c7,c11,1"::"r"(p+i):"memory");
    __asm__ volatile("dsb sy\n mcr p15,0,%0,c7,c5,0\n dsb sy\n isb"::"r"(0):"memory");
}
void cart_display(const unsigned *pixels){
    static unsigned last;
    cart_fullscreen=1;
    volatile unsigned *dst=(void*)PS101_FB;
    for(unsigned y=0;y<240;y++,dst+=640)for(unsigned x=0;x<320;x++){
        unsigned c=*pixels++;
        unsigned v=((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
        dst[x]=dst[320+x]=v|(v<<16);
    }
    __asm__ volatile("dsb sy":::"memory");
    do{feed();input_frame(0);}while(REG(0x10008028)-last<PS101_TICKS/30);
    last=REG(0x10008028);
}

/* Mutually exclusive with Quake's heap. The dashboard retains its own heap. */
void *full_alloc(unsigned n){return n<=0x0a000000u?(void *)0x94000000u:NULL;}
void full_free(void *p,unsigned n){}
int full_assets(const char *name,void *p,unsigned n){
    if(fast_init()){fast_stop();return 0;}
    int ok=f_mount(&fs,"",1)==FR_OK&&bank_read(name,p,n)==(int)n;
    bank_close();
    return ok;
}
unsigned full_keys(void){input_frame(0);return held_buttons();}
void full_display(const unsigned *p,unsigned w,unsigned h,unsigned stride){
    static unsigned last;
    cart_fullscreen=1;
    unsigned dw=640,dh=640*h/w;
    if(dh>480){dh=480;dw=480*w/h;}
    if(!dw||!dh)return;
    unsigned x0=(640-dw)/2,y0=(480-dh)/2;
    unsigned short map[640];
    for(unsigned x=0;x<dw;x++)map[x]=x*w/dw;
    volatile unsigned short *dst=(void *)PS101_FB;
    for(unsigned y=0;y<480;y++,dst+=640){
        if(y<y0||y>=y0+dh){
            for(unsigned x=0;x<640;x++)dst[x]=0;
            continue;
        }
        const unsigned *row=p+(y-y0)*h/dh*stride;
        for(unsigned x=0;x<x0;x++)dst[x]=0;
        for(unsigned x=0;x<dw;x++){
            unsigned c=row[map[x]];
            dst[x0+x]=((c>>8)&0xf800)|((c>>5)&0x7e0)|((c>>3)&31);
        }
        for(unsigned x=x0+dw;x<640;x++)dst[x]=0;
    }
    __asm__ volatile("dsb sy":::"memory");
    do{feed();input_frame(0);}while(REG(0x10008028)-last<PS101_TICKS/60);
    last=REG(0x10008028);
}
