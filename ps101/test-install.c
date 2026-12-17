#include <stdio.h>
#include <stdlib.h>
#define HOST
#include "card-install.c"
#ifdef DASH_INSTALL
DSTATUS disk_initialize(BYTE d){return d?STA_NOINIT:0;}
DSTATUS disk_status(BYTE d){return disk_initialize(d);}
#endif
BYTE *pak,*engine;
static BYTE *input(const char *name,unsigned size){
    FILE *f=fopen(name,"rb");
    BYTE *p=malloc(size);
    if(!p||!f||fread(p,1,size,f)!=size||fgetc(f)!=EOF)exit(2);
    fclose(f);
    return p;
}
static FILE *card;
static int fail_on, writes;
void feed(void) {}
void line(int r,const char *s) { puts(s); }
void value(int r,const char *s,unsigned n) {printf("%s %08X\n",s,n);}
int sd_read(unsigned sector,BYTE *buf) {
    return !fseek(card,(long)sector*512,SEEK_SET) && fread(buf,1,512,card)==512;
}
int soft_write(unsigned sector,const BYTE *buf) {
    if (++writes>=fail_on && fail_on) return 0;
    return !fseek(card,(long)sector*512,SEEK_SET) && fwrite(buf,1,512,card)==512 && !fflush(card);
}
int main(int argc,char **argv) {
    if (argc!=4) return 2;
    pak=input("out/PAK0.PAK",PS101_PAK_BYTES);
    engine=input("out/glquake.arm",ENGINE_SIZE);
    card=fopen(argv[1],"rb+");
    FILE *f=fopen(argv[2],"rb");
    if (!card || !f) return 2;
    BYTE *plan=malloc(MAX_KERNEL);
    unsigned n=fread(plan,1,MAX_KERNEL,f);
    fail_on=atoi(argv[3]);
    const char *error=install(plan,n);
    printf("%s\nWRITES %d\n",error?error:"OK",writes);
    free(plan);fclose(card);fclose(f);
    return !!error;
}
