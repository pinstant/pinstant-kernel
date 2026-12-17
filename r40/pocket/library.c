#include "pocket.h"
#include "ff.h"
#include "cart.h"
#define CAP 100
static char names[CAP][128];
static int num;
static void *rom;
static const char *formats[]={"nes","gb","gbc","a26","md","sfc"};
static const char *labels[]={"NES","Game Boy","Game Boy Color","Atari 2600","Mega Drive","SNES"};
static unsigned kind[CAP];
const char *library_format(int i){return formats[kind[i]];}
const char *library_label(int i){return labels[kind[i]];}
int library_scan(void){
    num=1;
    strcpy(names[0],"Starline");
    if(REPORT[35]!=2)return num;
    for(unsigned fmt=0;fmt<6;fmt++){
    char path[40];snprintf(path,sizeof path,"0:/roms/%s",formats[fmt]);
    DIR dir;FILINFO info;
    if(f_opendir(&dir,path)!=FR_OK)continue;
    for(int n=0;n<1500&&num<CAP;n++){
        if(f_readdir(&dir,&info)!=FR_OK||!info.fname[0])break;
        size_t len=strlen(info.fname);
        const char *ext=strrchr(info.fname,46);
        if(!ext||len<4||len>=sizeof names[0]||info.fname[0]=='.'||(info.fattrib&(AM_DIR|AM_HID|AM_SYS))||
            info.fsize>8u*1024*1024||info.fsize<(fmt==3?1024:16400)||strcasecmp(ext+1,formats[fmt]))continue;
        if(!strcasecmp(info.fname,"Starline.nes"))continue;
        int i=num++;
        while(i>1&&strcasecmp(names[i-1],info.fname)>0){strcpy(names[i],names[i-1]);kind[i]=kind[i-1];i--;}
        kind[i]=fmt;strcpy(names[i],info.fname);
    }
    f_closedir(&dir);
    }
    REPORT[42]=num;
    return num;
}
const char *library_name(int index){return index>=0&&index<num?names[index]:"";}
void library_close(void){free(rom);rom=NULL;}
const void *library_open(int index,unsigned *size){
    library_close();
    if(index<0||index>=num)return NULL;
    char path[180];
    if(!index)strcpy(path,"0:/pinstant/Starline.nes");
    else snprintf(path,sizeof path,"0:/roms/%s/%s",library_format(index),names[index]);
    FIL file;
    if(REPORT[35]==2&&f_open(&file,path,FA_READ)==FR_OK){
        unsigned n=f_size(&file),done=0;
        if(n>=(kind[index]==3?1024:16400)&&n<=8*1024*1024&&(index||n==sizeof cart)){
            rom=malloc(n);
            if(rom&&f_read(&file,rom,n,&done)==FR_OK&&done==n&&(index||!memcmp(rom,cart,n))){
                *size=n;f_close(&file);REPORT[43]=n;return rom;
            }
            library_close();
        }
        f_close(&file);
    }
    if(index)return NULL;
    *size=sizeof cart;return cart;
}
