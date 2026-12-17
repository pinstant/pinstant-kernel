/* Control plane observations only while the CONNSYS island is off. */
#include <string.h>
#include "pmic.h"
#ifdef CONN_TEST
#include "conn.h"
#endif
#define MSD(off) REG(0x11230000u+(off))
/* Only CMD17 within the stock /system partition. Keep the eMMC selected
 * by LK, including its negotiated bus width, speed and partition. */
static int system_sector(unsigned n,unsigned *p){
    if(n>=0x300000||MSD(0x3c)&3||MSD(0x14)&255)return 0;
    unsigned cfg=MSD(0),cnt=MSD(0x50);
    MSD(0)=cfg|8;
    MSD(0x50)=1;
    MSD(0xc)=MSD(0xc);
    MSD(0x38)=0x28000+n;
    __asm__ volatile("dsb sy":::"memory");
    MSD(0x34)=0x02000891;
    unsigned i=0,irq=0;
    for(unsigned k=0;k<500000;k++){
        irq=MSD(0xc);
        if(irq&0xc600)break;
        if(i<128 && (MSD(0x14)&255)>=4)p[i++]=MSD(0x1c);
        if(i==128 && (irq&0x1000))break;
    }
    MSD(0xc)=irq;
    MSD(0x50)=cnt;
    MSD(0)=cfg;
    if(i==128 && (irq&0xd700)==0x1100)return 1;
    value(3,"IRQ ERR",irq);value(4,"WORDS",i);value(5,"R1",MSD(0x40));
    return 0;
}
static unsigned ipg;
struct inode { unsigned data[64]; };
static int inode_load(unsigned id,struct inode *ino){
    unsigned b[128];
    if(!id||!ipg)return 0;
    unsigned group=(id-1)/ipg,idx=(id-1)%ipg;
    if(group>=12||!system_sector(8,b))return 0;
    unsigned table=b[group*8+2];
    if(!table||table>=0x60000||!system_sector(table*8+idx/2,b))return 0;
    memcpy(ino,b+(idx%2)*64,256);
    return (ino->data[8]&0x80000)&&((ino->data[10]&65535)==0xf30a);
}
static int extent(const struct inode *ino,unsigned n,unsigned *out){
    const unsigned *d=ino->data+10;
    if(d[1]>>16||d[0]>>16>4)return 0;
    for(unsigned j=0;j<(d[0]>>16);j++){
        const unsigned *e=d+3+j*3;
        if(e[1]>32768||n<e[0]||n-e[0]>=e[1])continue;
        unsigned b=e[2]+n-e[0];
        if(b>=0x60000)return 0;
        feed();
        for(unsigned k=0;k<8;k++)if(!system_sector(b*8+k,out+k*128))return 0;
        return 1;
    }
    return 0;
}
static unsigned find_entry(unsigned dir,const char *name){
    struct inode ino;
    unsigned buf[1024];
    unsigned char *b=(void*)buf;
    if(!inode_load(dir,&ino)||(ino.data[0]&0xf000)!=0x4000)return 0;
    unsigned len=0;
    if(name)while(name[len])len++;
    for(unsigned i=0;i<16&&4096*i<ino.data[1];i++){
        if(!extent(&ino,i,buf))return 0;
        for(unsigned off=0;off<=4088;){
            unsigned reclen=b[off+4]+b[off+5]*256,n=b[off+6];
            if(reclen<8+n||reclen%4||off+reclen>4096)return 0;
            if(buf[off/4]){
                if(name&&n==len&&!memcmp(name,b+off+8,n))return buf[off/4];
                if(!name&&n>2&&n<56){
                    char file[56];
                    memcpy(file,b+off+8,n);file[n]=0;
                    line(2,file);
                }
            }
            off+=reclen;
        }
    }
    return 0;
}
static int fetch_fw(unsigned dir,const char *name,unsigned base){
    struct inode ino;
    if(!inode_load(find_entry(dir,name),&ino)||(ino.data[0]&0xf000)!=0x8000)return 0;
    unsigned n=ino.data[1],crc=~0u;
    if(!n||n>0x80000)return 0;
    value(1,name,n);
    for(unsigned j=0;j*4096<n;j++){
        unsigned *p=(void*)(base+j*4096);
        if(!extent(&ino,j,p))return 0;
        for(unsigned k=0;k<4096&&k+j*4096<n;k++){
            crc^=((unsigned char*)p)[k];
            for(int b=0;b<8;b++)crc=(crc>>1)^((0u-(crc&1))&0xedb88320u);
        }
    }
    value(2,"CRC",~crc);
    if((base==0x82000000&&(n!=0x13b88||~crc!=0x632e2ce0))||
       (base==0x82080000&&(n!=0x6010||~crc!=0xb990ace9))||
       (base==0x82100000&&(n!=0x403a0||~crc!=0x818345f3))||
       (base==0x82180000&&(n!=0x50||~crc!=0x4c74f9da)))return 0;
    return n;
}
static void wifi_test(void){
    value(1,"CONN POWER",REG(0x10006280));
    value(2,"SPM",REG(0x1000660c));
    value(3,"SPM2",REG(0x10006610));
    value(4,"RST",REG(0x10007018));
    value(5,"PERI",REG(0x10003018));
    value(6,"CLK",REG(0x10000060));
    value(7,"INFRA",REG(0x10001048));
    value(6,"PROTECT",REG(0x10001220));
    value(5,"PROT ACK",REG(0x10001228));
    value(4,"EMI",REG(0x10001310));
    unsigned x;
    if(read16(0x512,&x))value(2,"VCN18",x);
    if(read16(0x41c,&x))value(3,"VCN28",x);
    if(read16(0x416,&x))value(4,"VCN33 BT",x);
    if(read16(0x418,&x))value(5,"VCN33 WIFI",x);
    if(!(REG(0x10003018)&4096)){
        value(1,"MSDC0",MSD(0));
        value(2,"BUS",MSD(0x30));
        value(3,"STA",MSD(0x3c));
        value(4,"CMD",MSD(0x34));
        value(5,"IRQ",MSD(0x0c));
        value(6,"FIFO",MSD(0x14));
        value(7,"IO",MSD(0x04));
        unsigned b[128];
        if(system_sector(2,b)){
            value(1,"EXT MAGIC",b[14]&65535);
            value(2,"BLOCK SHIFT",b[6]);
            value(3,"BLOCK COUNT",b[1]);
            value(4,"INODE SIZE",b[22]&65535);
            value(5,"FEATURES",b[24]);
            if((b[14]&65535)!=0xef53||b[6]!=2||b[1]!=0x60000||
                (b[22]&65535)!=256||b[24]!=0x42)return;
            ipg=b[10];
            unsigned etc=find_entry(2,"etc"),fw=find_entry(etc,"firmware");
            value(6,"ETC",etc);value(7,"FW",fw);
            if(!fetch_fw(fw,"ROMv1_patch_1_0_hdr.bin",0x82000000)||
               !fetch_fw(fw,"ROMv1_patch_1_1_hdr.bin",0x82080000)||
               !fetch_fw(fw,"WIFI_RAM_CODE_SOC",0x82100000))return;
            unsigned len=fetch_fw(fw,"WMT_SOC.cfg",0x82180000);
            char *s=(void*)0x82180000;
            for(unsigned i=0;i+5<len;i++)if(!memcmp(s+i,"clock",5)){
                char buf[31];unsigned k=0;
                while(i+k<len&&k<30&&s[i+k]>=32){buf[k]=s[i+k];k++;}
                buf[k]=0;line(5,buf);
#ifdef CONN_TEST
                if(k==12&&!memcmp(buf,"clock_flag=1",12))conn_test();
#endif
            }
        }
    }
}
