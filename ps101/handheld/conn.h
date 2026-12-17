/* MT6592 integrated connectivity. Probe the ROM before any
 * patch download or radio enable. Use the measured shared-clock variant. */
#define CPWR 0x10006280u
#define SPMKEY 0x10006000u
#define PROT 0x10001220u
#define EMI 0x10001310u
#define BT(off) (0x1100c000u+(off))
#define LSR REG(BT(0x14))
static void wr(unsigned a,unsigned v){REG(a)=v;__asm__ volatile("dsb sy":::"memory");}
static int wait_ack(unsigned a,unsigned mask,unsigned v){
    for(unsigned i=0;i<200000;i++)if((REG(a)&mask)==v)return 1;
    return 0;
}
static int wait_conn(unsigned on){
    return wait_ack(0x1000660c,2,on)&&wait_ack(0x10006610,2,on);
}
#include "stp.h"
static unsigned saved_cfg,bt_regs[]={4,12,0x4c,0x60,0x6c},saved_bt[5];
static void conn_finish(int stage);
static void conn_test(void){
    unsigned cid,rail,x;
    if(!read16(0x100,&cid)||(cid!=0x1023&&cid!=0x2023)||
       !read16(0x512,&rail)||rail||!read16(0x41c,&x)||x||
       REG(CPWR)!=0x112||!wait_conn(0)||REG(EMI)||REG(PROT)||
       (REG(0x10001048)&4096)||(REG(0x10003018)&(1u<<20))){
        line(1,"SKIP CONN");return;
    }
    /* Shared RAM is reserved in the otherwise unused 0x824 MiB section. */
    memset((void*)0x82400000,0,0x100000);
    saved_cfg=REG(SPMKEY);
    wr(EMI,0x1824);
    if(REG(EMI)!=0x1824)goto restore;
    if(!set_bit(0x512,0x4000))goto restore;
    delay(100000);
    if(!read16(0x512,&x)||!(x&0x8000))goto restore;
    wr(SPMKEY,0xb160001);
    wr(CPWR,0x116);wr(CPWR,0x11e);
    if(!wait_conn(2))goto disable;
    wr(CPWR,0x10e);wr(CPWR,0x10c);wr(CPWR,0x10d);wr(CPWR,13);
    delay(2000000);
    if(!wait_ack(PROT+8,0x104,0))goto disable;
    unsigned id=REG(0x18070008);
    value(1,"CONN ID",id);
    if(id==0x6592||id==0x6582){
        for(int i=0;i<5;i++)saved_bt[i]=REG(BT(bt_regs[i]));
        wr(BT(4),0);wr(BT(12),0);wr(BT(0x6c),1);wr(BT(0x60),0x18);wr(BT(0x4c),4);
        for(unsigned k=0;k<32&&(LSR&1);k++)(void)REG(BT(0));
        btif_id();
#ifdef PS101_STATION
        if(authorised)return;
#endif
        conn_finish(3);return;
    }
    conn_finish(2);return;
disable:
    conn_finish(1);return;
restore:
    conn_finish(0);
}
static void conn_finish(int stage){
    unsigned x;
    if(!stage)goto restore;
    if(stage==1)goto disable;
    if(stage==3)for(int i=4;i>=0;i--)wr(BT(bt_regs[i]),saved_bt[i]);
    wr(PROT,0x104);
    if(!wait_ack(PROT+8,0x104,0x104)){line(1,"CONN BUS TIMEOUT");return;}
disable:
    wr(CPWR,REG(CPWR)|0x100);
    wr(CPWR,REG(CPWR)|2);
    wr(CPWR,(REG(CPWR)&~1u)|16);
    wr(CPWR,0x112);
    if(!wait_conn(0)){line(1,"CONN STOP TIMEOUT");return;}
    wr(PROT,0);
restore:
    wr(SPMKEY,0xb160000|(saved_cfg&1));
    wr(EMI,0);
    if(wait_state(0))wr(0x1000d09c,0x80000000u|(0x512u<<15));
    delay(100000);
    if(read16(0x512,&x))value(3,"FINAL VCN18",x);
    if(read16(0x416,&x))value(4,"FINAL VCN33",x);
    value(2,"FINAL POWER",REG(CPWR));
    value(1,"FINAL EMI",REG(EMI));
}
