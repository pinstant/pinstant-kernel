#include "board.h"
#include "card-cache.h"
#include "handheld/wifi.h"
#define TIMER REG(0x10008028)
extern void bench_msdc(const unsigned char *reference);
void run(void){
    unsigned char ref[512];
    unsigned block[128];
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    const char *err=sd_init();
    if(err){line(3,err);return;}
    card_fast();
    unsigned t=TIMER;
    for(unsigned i=0;i<64;i++){
        feed();
        if(!sd_read(0,ref)||ref[510]!=85||ref[511]!=170){line(3,"SD FAILED");goto done;}
    }
    value(3,"SOFT TICKS",TIMER-t);
    t=TIMER;
    for(unsigned i=0;i<64;i++){
        feed();
        if(!system_sector(2,block)){line(3,"EMMC FAILED");break;}
        if(i==63)value(3,"EMMC TICKS",TIMER-t);
    }
    bench_msdc(ref);
done:
    card_leave();
}
