/* Experimental MT6592 MSDC1 only. Check stock pin mux and power rails.
 * One-bit, low-speed PIO, SDHC/SDXC only. Never issue a media write. */
#include "board.h"
#define M(off) REG(0x11240000u+(off))
#define CFG M(0)
#define IRQ M(0x0c)
#define FIFO M(0x14)
#define RESP M(0x40)
#define LIMIT 2000000u
static uint32_t state;
static int software;
extern const char *soft_init(void);
extern int soft_read(unsigned sector, unsigned char *dst);

static int wait_bits(volatile unsigned *reg,unsigned mask,unsigned value) {
    for (unsigned i=0;i<LIMIT;i++) {
        if ((*reg&mask)==value) return 1;
    }
    return 0;
}
static int cmd(unsigned n,unsigned response,uint32_t arg) {
    if (!wait_bits(&M(0x3c),3,0)) return 0;
    IRQ=IRQ;
    M(0x38)=arg;
    __asm__ volatile("dsb sy" ::: "memory");
    M(0x34)=n | (response<<7) | (n==17 ? (512u<<16)|(1u<<11) : 0);
    for (unsigned i=0;i<LIMIT;i++) {
        state=IRQ;
        if (state&0x600) break;
        if (state&0x100) return 1;
    }
    value(3,"CMD HEX",n);
    value(4,"IRQ",state);
    value(5,"PINS",M(8));
    return 0;
}
const char *sd_init(void) {
    const char *error=slot_setup();
    if (error) return error;
    const unsigned gate=1u<<13;
    if (REG(0x10003018)&gate) REG(0x10003010)=gate;
    if (!wait_bits(&REG(0x10003018),gate,0)) return "SD CLOCK GATED";
    unsigned source=REG(0x10000070)&255;
    value(7,"CLOCK",source);
    if (source&128) REG(0x10000070)&=~128u;
#ifndef SOFT_ONLY
    for (unsigned attempt=0;attempt<6;attempt++) {
        feed();
        unsigned div=attempt<2 ? 192 : attempt<4 ? 130 : (source&7) ? 240 : 26;
        CFG=(div+1)<<8|9;
        if (!wait_bits(&CFG,128,128)) break;
        CFG=div<<8|11;
        if (!wait_bits(&CFG,128,128)) break;
        CFG|=4;
        if (!wait_bits(&CFG,4,0)) break;
        M(8)&=~1u;
        M(0x10)=0;
        FIFO=1u<<31;
        if (!wait_bits(&FIFO,1u<<31,0)) break;
        M(0xec)=M(0xf0)=M(0xf4)=0;
        M(0xb4)=0xffff00c9u;
        M(0x04)=8|((attempt&1)<<1);
        M(0x30)=(32u<<24)|(1u<<19);
        CFG=div<<8|11;
        delay(8000000);
        if (attempt&1) CFG&=~2u;
        if (!cmd(0,0,0)) continue;
        delay(2000000);
        if (cmd(8,1,0x1aa) && (RESP&0xfff)==0x1aa) goto answered;
    }
#endif
    CFG&=~2u;
    software=1;
    line(2,"SOFTWARE SD");
    for (unsigned tries=1;;tries++) {
        feed();
        value(3,"TRY",tries);
        error=soft_init();
        if (!error) return 0;
        line(2,error);
        if (tries>=3) return error;
        feed(); delay(1000000);
    }
answered:
    line(2,"SD ANSWER");
    for (int i=0;;i++) {
        feed();
        if (!cmd(55,1,0) || !(RESP&32) || !cmd(41,3,0x40ff8000)) return "SD ACMD41";
        if (RESP&0x80000000) break;
        if (i>=200) return "SD NOT READY";
        delay(1000000);
    }
    if (!(RESP&0x40000000)) return "NEED SDHC";
    if (!cmd(2,2,0)) return "SD CMD2";
    if (!cmd(3,1,0)) return "SD CMD3";
    unsigned rca=RESP&0xffff0000;
    if (!rca || !cmd(7,7,rca)) return "SD SELECT";
    return 0;
}
int sd_read(uint32_t sector,unsigned char *dst) {
    if (software) return soft_read(sector,dst);
    M(0x50)=1;
    if (!cmd(17,1,sector) || (RESP&0xfdffe008)) return 0;
    unsigned bytes=0;
    for (unsigned i=0;i<LIMIT;i++) {
        unsigned s=IRQ;
        if (s&0xc000) return 0;
        if (bytes<512 && (FIFO&255)>=4) {
            uint32_t word=M(0x1c);
            for (int j=0;j<4;j++) dst[bytes++]=word>>(8*j);
        } else if (bytes==512 && (s&0x1000)) return 1;
    }
    return 0;
}
