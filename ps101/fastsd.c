/* Read-only MSDC1. Switch the already-selected SDHC card from GPIO to
 * the SoC controller, and check the same sector through both interfaces.
 * No eMMC registers, voltage changes, DMA or write commands. */
#include "board.h"
#include <string.h>
#define M(off) REG(0x11240000u+(off))
#define CFG M(0)
#define IRQ M(0xc)
#define FIFO M(0x14)
#define TIMER REG(0x10008028)
static unsigned use_hw;
extern int soft_wide(void);
static int wide;
static int wait_clear(volatile unsigned *addr, unsigned mask) {
    unsigned t=TIMER;
    do {if(!(*addr&mask))return 1;} while(TIMER-t<130000);
    return 0;
}
static int start(unsigned div,unsigned edge) {
    CFG=(div<<8)|9;
    unsigned t=TIMER;
    while(!(CFG&128))if(TIMER-t>130000)return 0;
    CFG|=4;
    if(!wait_clear(&CFG,4))return 0;
    M(8)&=~1u;
    M(0x10)=0;
    FIFO=1u<<31;
    if(!wait_clear(&FIFO,1u<<31))return 0;
    M(0xec)=M(0xf0)=M(0xf4)=0;
    M(0xb4)=0xffff00c9u;
    M(4)=8|edge;
    M(0x30)=(32u<<24)|(1u<<19)|(wide<<16);
    IRQ=IRQ;
    CFG=(div<<8)|27;
    return 1;
}
static int read_hw(unsigned lba,unsigned char *p) {
    if(!wait_clear(&M(0x3c),3)||(FIFO&255))return 0;
    M(0x50)=1;
    IRQ=IRQ;
    M(0x38)=lba;
    __asm__ volatile("dsb sy":::"memory");
    M(0x34)=0x02000891;
    unsigned t=TIMER,n=0;
    do {
        unsigned irq=IRQ;
        if(irq&0xc600)return 0;
        unsigned avail=FIFO&255;
        while(avail>=4 && n<512){
            unsigned w=M(0x1c);
            p[n++]=w;p[n++]=w>>8;p[n++]=w>>16;p[n++]=w>>24;
            avail-=4;
        }
        if(n==512 && (irq&0x1100)==0x1100)return !(M(0x40)&0xfdffe008);
    }while(TIMER-t<1300000);
    return 0;
}
static void route_hw(void) {
    REG(0x10005078)=0x7000;
    REG(0x10005784)=0x1000;
    REG(0x10005794)=9;
    __asm__ volatile("dsb sy":::"memory");
}
static int match_block(const unsigned char *reference) {
    unsigned char b[512];
    return read_hw(0,b)&&!memcmp(b,reference,512);
}
/* MT6592 needs CKDRVEN as well as CKPDN for the clock to reach
 * GPIO125. The first card sector must match at each bus width. */
static int select_bus(int four) {
    unsigned char reference[512];
    if(!sd_read(0,reference))return 0;
    if(four && !soft_wide())return 0;
    wide=four;
    route_hw();
    if(!start(2,0)||!match_block(reference))return 0;
    use_hw=1;
    return 1;
}
static const char *reset_card(void) {
    use_hw=0;
    CFG&=~18u;
    return sd_init();
}
const char *fast_init(void) {
    use_hw=0;
    const char *error=sd_init();
    if(error)return error;
    if(select_bus(1)){line(2,"SD 4 BIT");return 0;}
    if(!reset_card() && select_bus(0)){line(2,"SD 1 BIT");return 0;}
    return reset_card();
}
int fast_read(unsigned sector,unsigned char *dst) {
    if(use_hw){
        if(read_hw(sector,dst))return 1;
        if(!reset_card() && select_bus(0) && read_hw(sector,dst))return 1;
        if(reset_card())return 0;
    }
    return sd_read(sector,dst);
}
void fast_stop(void) {
    if(use_hw){CFG&=~18u;use_hw=0;}
}
#ifdef SPEED_TEST
void bench_msdc(const unsigned char *reference) {
    unsigned char check[512];
    unsigned char *samples=(void*)0x83000000;
    for(unsigned i=0;i<64;i++){
        if(!sd_read(0xf40+i,samples+i*512)){line(3,"SAMPLE FAILED");return;}
    }
    for(int width=0;width<=1;width++){
        if(width && reset_card()){line(3,"RESET FAILED");return;}
        if(!select_bus(width)||!match_block(reference)){line(3,"BUS FAILED");return;}
        unsigned t=TIMER;
        for(unsigned i=0;i<64;i++){
            feed();
            if(!read_hw(0xf40+i,check)||memcmp(check,samples+i*512,512)){
                value(4,"MISMATCH",i);return;
            }
        }
        value(4,width?"FOUR TICKS":"ONE TICKS",TIMER-t);
    }
    fast_stop();
}
#endif
