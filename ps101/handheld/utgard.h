/* SPDX-License-Identifier: MIT
 * MT6592 Utgard, one GP and one PP. Mesa Lima command references and
 * license in MALI.md. The probe runs under U01 with ARM caches disabled.
 */
#include <string.h>
#define GPU 0x13040000u
#define GP GPU
#define PP (GPU+0x8000)
#define GM (GPU+0x3000)
#define PM (GPU+0x4000)
#define DIR 0x82ff0000u
#define ARENA 0x83000000u
#define VBASE 0x01000000u
#define MEM(x) ((unsigned *)(ARENA+(x)))
#define VA(x) (VBASE+(x))
enum { GP_CMDS=0x40000, PP_CMDS=0x2000, PLB_TABLE=0x4000, STATE=0x5000,
       SHADER=0x5100, PLB=0x10000, HEAP=0x100000, OUTPUT=0x200000 };
static inline void sync_bus(void){__asm__ volatile("dsb sy":::"memory");}
static inline void put(unsigned a,unsigned v){REG(a)=v;sync_bus();}
static int wait_bits(unsigned a,unsigned mask,unsigned wanted){
    for(unsigned i=0;i<250000;i++){
        if((REG(a)&mask)==wanted)return 1;
        if(!(i&8191))feed();
    }
    return 0;
}
static int l2_flush(unsigned a){
    put(a+16,1);
    return wait_bits(a+8,1,0);
}
static int l2_init(unsigned a){
    if(!l2_flush(a))return 0;
    put(a+28,3);
    put(a+24,28);
    return 1;
}
static int map_mmu(unsigned a){
    put(a+28,0);put(a+8,6);
    if(!wait_bits(a,~0u,0))return 0;
    put(a+24,3);
    put(a,DIR);
    put(a+8,4);
    put(a+8,0);
    return wait_bits(a+4,3,1);
}
#ifdef MFG_TEST
static void failure(void){
    value(1,"GP IRQ",REG(GP+0x24));
    value(2,"GP MMU",REG(GM+4));
    value(3,"GP FAULT",REG(GM+12));
    value(4,"PP IRQ",REG(PP+0x1020));
    value(5,"PP MMU",REG(PM+4));
    value(6,"PP FAULT",REG(PM+12));
}
#endif
static int reset_gp(void){
    put(GP+0x2c,0);put(GP+0x28,~0u);put(GP+32,1024);
    if(!wait_bits(GP+0x24,1u<<19,1u<<19))return 0;
    put(GP+40,~0u);
    return 1;
}
static int reset_pp(void){
    put(PP+0x1028,0);put(PP+0x1024,~0u);put(PP+0x100c,128);
    if(!wait_bits(PP+0x1020,4096,4096))return 0;
    put(PP+0x1024,~0u);
    return 1;
}
static int open_gpu(void){
    unsigned *pd=(void*)DIR,*pt=pd+1024;
    memset(pd,0,4096);
    for(int i=0;i<4;i++)pd[(VBASE>>22)+i]=(unsigned)(pt+i*1024)|1;
    for(int i=0;i<4096;i++)pt[i]=(ARENA+i*4096)|0x1df;
    sync_bus();
    unsigned off=REG(GPU+0x2008)&3;
    if(off){
        put(GPU+0x2000,off);
        if(!wait_bits(GPU+0x2008,3,0))return 0;
    }
    if(!l2_init(GPU+0x10000)||!l2_init(GPU+0x1000))return 0;
    return reset_gp()&&reset_pp()&&map_mmu(GM)&&map_mmu(PM);
}
static void cmd(unsigned **p,unsigned a,unsigned b){*(*p)++=a;*(*p)++=b;}
static unsigned *begin_tiles(unsigned tw,unsigned th){
    unsigned *p=MEM(GP_CMDS),*t=MEM(PP_CMDS);
    for(unsigned i=0;i<tw*th;i++){
        unsigned addr=VA(PLB+i*512);
        MEM(PLB_TABLE)[i]=addr;
        cmd(&t,0,0xb8000000|(i%tw)|((i/tw)<<8));
        cmd(&t,0xe0000002|(addr>>3),0xb0000000);
    }
    cmd(&t,0,0xbc000000);cmd(&t,0,0);
    cmd(&p,0x200,0x1000010b);
    cmd(&p,0,0x1000010c);
    cmd(&p,((tw-1)<<24)|((th-1)<<8),0x10000109);
    cmd(&p,tw,0x30000000);
    cmd(&p,VA(PLB_TABLE),0x28000001|(tw*th-1));
    return p;
}
static int run_gp(unsigned *end){
    cmd(&end,0,0x50000000);
    sync_bus();
    if(!l2_flush(GPU+0x10000))return 0;
    put(GP+8,VA(GP_CMDS));
    put(GP+12,VA(GP_CMDS)+(end-MEM(GP_CMDS))*4);
    put(GP+16,VA(HEAP));put(GP+20,VA(OUTPUT));
    put(GP+32,16);put(GP+32,2);
    return wait_bits(GP+0x24,2,2)&&wait_bits(GP+0x68,8,0);
}
static int run_pp(unsigned w,unsigned h,unsigned color,unsigned z){
    unsigned *rs=MEM(STATE);
    memset(rs,0,64);
    rs[8]=0xf008;rs[9]=VA(SHADER);rs[13]=0x100;
    unsigned *s=MEM(SHADER);
    s[0]=0x20425;s[1]=12;s[2]=0x01e007cf;s[3]=0xb0000000;s[4]=0x5f5;
    sync_bus();
    if(!l2_flush(GPU+0x1000))return 0;
    unsigned f[]={VA(PP_CMDS),VA(STATE),0,2,z,0,color,color,color,color,
                  w-1,h-1,0,0,0,0,1,h*2-1,0x77,1,0,0xe0c,0x8888};
    unsigned wb[]={2,VA(OUTPUT),3,0,0,w/2,4,0,0,0,0,0};
    for(unsigned i=0;i<23;i++)REG(PP+4*i)=f[i];
    for(unsigned i=0;i<12;i++)REG(PP+256+4*i)=wb[i];
    put(PP+0x100c,64);
    return wait_bits(PP+0x1020,1,1)&&wait_bits(PP+0x1008,1,0);
}
enum { RELOAD=0x5200, IDX=0x5300, RSW=0x5400, POS=0x5500, UV=0x5600,
       TEX=0x5700, DESC=0x5800, PIX=0x300000 };
static void tex_desc(unsigned *d,unsigned addr,unsigned w,unsigned h,unsigned wrap){
    memset(d,0,64);
    d[0]=0x96|(w<<18);d[1]=0x400;
    d[2]=0x1900|wrap|(w<<22);d[3]=(w>>10)|(h<<3)|65536;
    d[6]=addr<<24;d[7]=addr>>8;
}
static void sampler(void){
    static const unsigned shader[]={0x5e6,0xf1003c20,0,0x39001000,0xe4e,0x7cf,0,0};
    memcpy(MEM(RELOAD),shader,sizeof shader);
    *MEM(IDX)=0x020100;
}
static void draw_tex(unsigned **p,unsigned rs,unsigned pos,unsigned mode){
    cmd(p,VA(rs),0x80000000|(VA(pos)>>4));
    cmd(p,0x200,0x1000010b);cmd(p,0,0x1000010a);
    cmd(p,VA(IDX),0x10000101);cmd(p,VA(pos),0x10000100);
    cmd(p,3<<24,0x00200000|(mode<<16));
}
static void viewport(unsigned **p,unsigned wbits,unsigned hbits){
    cmd(p,0,0x10000107);cmd(p,wbits,0x10000108);
    cmd(p,0,0x10000105);cmd(p,hbits,0x10000106);
}
static void close_gpu(void){
    reset_gp();reset_pp();
    put(GM+8,6);put(PM+8,6);
}
#ifdef MFG_TEST
static int texture_test(unsigned mode){
    unsigned *p=begin_tiles(2,2);
    viewport(&p,0x42000000,0x42000000);
    sampler();
    static const float pos[]={32,0,0,1,0,0,0,1,0,32,0,1},uv[]={1,0,0,0,0,1,0,0};
    static const unsigned state[]={0,0,0xf03b1ad2,0xe,0xffff0000,7,7,0,0xf007,
       VA(RELOAD)|6,1,0,VA(TEX),0x4021,0,VA(UV)};
    memcpy(MEM(RSW),state,64);
    memcpy(MEM(POS),pos,sizeof pos);
    memcpy(MEM(UV),uv,sizeof uv);
    *MEM(TEX)=VA(DESC);
    tex_desc(MEM(DESC),VA(PIX),32,32,0x92000);
    for(unsigned i=0;i<1024;i++)MEM(PIX)[i]=0xff807000+i;
    draw_tex(&p,RSW,POS,mode);
    if(!reset_gp()||!reset_pp()||!run_gp(p)||!run_pp(32,32,0xff000000,0xffffff))return 0;
    unsigned bad=0;
    for(unsigned i=0;i<1024;i++){
        unsigned sum=(i&31)+(i>>5);
        if(mode==4&&sum==31)continue;
        bad+=MEM(OUTPUT)[i]!=(mode==4&&sum>31?0xff000000:MEM(PIX)[i]);
    }
    value(3,"FIRST",MEM(OUTPUT)[0]);value(3,"LAST",MEM(OUTPUT)[1023]);
    value(4,"BAD",bad);
    return bad==0;
}
static void utgard_test(void){
    line(1,"MALI TEST");
    value(2,"PMU",REG(GPU+0x2008));
    value(3,"GP L2",REG(GPU+0x10004));
    value(4,"PP L2",REG(GPU+0x1004));
    if(!open_gpu()){line(1,"INIT FAILED");failure();return;}
    line(1,"MMU READY");
    memset(MEM(OUTPUT),0x5a,4096);
    if(!run_gp(begin_tiles(2,2))){line(1,"GP FAILED");failure();goto done;}
    value(2,"PLB",MEM(PLB)[0]);
    if(!run_pp(32,32,0xff2163b4,0xffffff)){line(1,"PP FAILED");failure();goto done;}
    unsigned bad=0;
    for(unsigned i=0;i<1024;i++)bad+=MEM(OUTPUT)[i]!=0xff2163b4;
    value(3,"PIXEL",MEM(OUTPUT)[0]);
    value(4,"ERRORS",bad);
    if(!bad)line(5,"CLEAR PASS");
    if(texture_test(15))line(5,"BLIT PASS");else failure();
    if(texture_test(4))line(5,"TRI PASS");else failure();
done:
    close_gpu();
}
#endif
