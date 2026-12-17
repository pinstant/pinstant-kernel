/* MT6592 MFG power island. Keep the LK clock and
 * voltage selection. Never access the GPU while the domain is isolated. */
#define MFG REG(0x10006214)
#ifdef UTGARD
#include "utgard.h"
#endif
static void sync_mfg(unsigned x){MFG=x;__asm__ volatile("dsb sy":::"memory");}
static int power_ack(unsigned on){
    for(unsigned i=0;i<100000;i++){
        if((REG(0x1000660c)&16)==on && (REG(0x10006610)&16)==on)return 1;
    }
    return 0;
}
static unsigned mfg_cfg,mfg_gate;
static int mfg_up;
static void mfg_stop(void){
    if(!mfg_up)return;
    if(mfg_gate)REG(0x13000004)=1;
    sync_mfg(MFG|0xf00);
    for(unsigned i=0;i<100000 && !(MFG&4096);i++){}
    if(MFG&4096){
        sync_mfg(MFG|2);
        sync_mfg((MFG&~1)|16);
        sync_mfg(MFG&~12);
        power_ack(0);
    }
    REG(0x10006000)=0x0b160000|(mfg_cfg&1);
    mfg_up=0;
}
static int mfg_start(void){
    if(!power_ack(0)||MFG!=0x1f12||(REG(0x10000050)&0x008f0000)!=0x00010000){
        return 0;
    }
    mfg_cfg=REG(0x10006000);
    mfg_gate=0;
    REG(0x10006000)=0x0b160001;
    sync_mfg(MFG|4);
    sync_mfg(MFG|8);
    if(power_ack(16)){
        sync_mfg(MFG&~16);
        sync_mfg(MFG&~2);
        sync_mfg(MFG|1);
        sync_mfg(MFG&~0xf00);
        for(unsigned i=0;i<100000 && (MFG&4096);i++){}
        mfg_up=1;
        if(!(MFG&4096)){
            mfg_gate=REG(0x13000000)&1;
            REG(0x13000008)=1;
            __asm__ volatile("dsb sy":::"memory");
            if(!(REG(0x13000000)&1)){
                if(REG(0x1304006c)==0x0d070000&&REG(0x13049000)==0xcf070000)return 1;
            }
        }
        mfg_stop();
    }else{
        sync_mfg(MFG&~12);
        power_ack(0);
        REG(0x10006000)=0x0b160000|(mfg_cfg&1);
    }
    return 0;
}
#ifdef MFG_TEST
static void gpu_test(void){
    if(!mfg_start()){line(4,"MFG FAILED");return;}
    value(3,"MFG ON",MFG);
    value(4,"GP VERSION",REG(0x1304006c));
    value(5,"PP VERSION",REG(0x13049000));
#ifdef UTGARD
    utgard_test();
#endif
    mfg_stop();
    value(7,"MFG END",MFG);
}
#endif
