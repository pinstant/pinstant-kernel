/* Native, one-bit SD via the MSDC1 pins. Only the RAM updater builds CMD24.
 * On this board only use after the slot and rail checks in slot.c. */
#include "board.h"
#define G(off) REG(0x10005000u+(off))
#define CLK (1u<<13)
#define CMD (1u<<12)
#define DAT (1u<<14)
#define DOUT_SET G(0x474)
#define DOUT_CLR G(0x478)
#define OUTPUT G(0x074)
#define INPUT G(0x078)
static unsigned response;
static int selected;
#if defined(SD_UPDATE) || defined(FAST_SD)
static unsigned selected_rca;
#endif
static void half(void) {
    __asm__ volatile("dsb sy" ::: "memory");
    delay(8);
}
static unsigned tick(void) {
    if(selected){
        /* All three ordered accesses are to the same GPIO peripheral. */
        DOUT_SET=CLK;
        unsigned pins=G(0x570);
        DOUT_CLR=CLK;
        return pins;
    }
    half();
    DOUT_SET=CLK;
    half();
    unsigned pins=G(0x570);
    DOUT_CLR=CLK;
    return pins;
}
static void clocks(unsigned count) {
    while (count--) tick();
}
static unsigned crc7(unsigned crc,unsigned byte) {
    for (int bit=7;bit>=0;bit--) {
        unsigned feedback=((crc>>6)^(byte>>bit))&1;
        crc=((crc<<1)&127)^(feedback?9:0);
    }
    return crc;
}
static int command(unsigned op,unsigned arg,unsigned bits) {
    unsigned char frame[6]={64|op,arg>>24,arg>>16,arg>>8,arg,0};
    unsigned crc=0;
    for (int i=0;i<5;i++) crc=crc7(crc,frame[i]);
    frame[5]=(crc<<1)|1;
    clocks(10);
    DOUT_SET=CMD;
    OUTPUT=CMD;
    for (int b=0;b<6;b++) for (int i=7;i>=0;i--) {
        if ((frame[b]>>i)&1) DOUT_SET=CMD;
        else DOUT_CLR=CMD;
        tick();
    }
    INPUT=CMD;
    if (!bits) return 1;
    unsigned n=0;
    while (tick()&CMD) if (++n==256) return 0;
    unsigned char rx[17];
    unsigned byte=0;
    for (unsigned i=1;i<bits;i++) {
        byte=(byte<<1)|!!(tick()&CMD);
        if ((i&7)==7) rx[i>>3]=byte;
    }
    if (bits==136) return (rx[16]&1)!=0;
    if (op!=41) {
        crc=0;
        for (int i=0;i<5;i++) crc=crc7(crc,rx[i]);
        if (rx[0]!=op || rx[5]!=((crc<<1)|1)) return 0;
    } else if (rx[0]!=63) return 0;
    response=((unsigned)rx[1]<<24)|(rx[2]<<16)|(rx[3]<<8)|rx[4];
    return 1;
}
static int ready(void) {
    for (unsigned i=0;i<500000;i++) {
        if (tick()&DAT) return 1;
        if (!(i&1023)) feed();
    }
    return 0;
}
const char *soft_init(void) {
    selected=0;
    /* Only clock and command can become outputs. DAT3 stays pulled high. */
    INPUT=CMD|DAT;
    DOUT_CLR=CLK;
    OUTPUT=CLK;
    G(0x788)=7<<12; /* GPIO124 */
    G(0x798)=63;    /* GPIO125 and 126 */
    clocks(100);
    unsigned pins=G(0x570)&(CLK|CMD|DAT);
    value(4,"GPIO",pins);
    if (!(pins&CMD)) return "WIRE CMD LOW";
    if (!(pins&DAT)) return "WIRE D0 LOW";
    command(0,0,0);
    clocks(128);
    if (!command(8,0x1aa,48) || (response&0xfff)!=0x1aa) return "WIRE CMD8";
    line(2,"WIRE ANSWER");
    for (int i=0;;i++) {
        feed();
        if (!command(55,0,48) || !command(41,0x40ff8000,48)) return "WIRE OCR";
        if (response&0x80000000u) break;
        if (i>=100) return "WIRE BUSY";
        clocks(128);
    }
    if (!(response&0x40000000)) return "NEED SDHC";
    if (!command(2,0,136)) return "WIRE CMD2";
    if (!command(3,0,48)) return "WIRE CMD3";
    unsigned rca=response&0xffff0000;
    if (!rca || !command(7,rca,48) || !ready()) return "WIRE SELECT";
    selected=1;
#if defined(SD_UPDATE) || defined(FAST_SD)
    selected_rca=rca;
#endif
    return 0;
}
#ifdef FAST_SD
int soft_wide(void) {
    return command(55,selected_rca,48)&&(response&32)&&
           command(6,2,48)&&!(response&0xfdffe008);
}
#endif
static int read_block(unsigned sector,unsigned char *dst) {
    if (!command(17,sector,48) || (response&0xfdffe008)) return 0;
    for (unsigned n=0;tick()&DAT;n++) {
        if (!(n&1023)) feed();
        if (n==200000) return 0;
    }
    uint16_t crc=0,received=0;
    for (int i=0;i<512;i++) {
        unsigned byte=0;
        for (int j=0;j<8;j++) byte=(byte<<1)|!!(tick()&DAT);
        *dst++=byte;
        crc^=byte<<8;
        for (int j=0;j<8;j++) crc=(crc<<1)^((crc&0x8000)?0x1021:0);
        if (!(i&127)) feed();
    }
    for (int j=0;j<16;j++) received=(received<<1)|!!(tick()&DAT);
    unsigned end=tick()&DAT;
    clocks(10);
    return end && crc==received;
}
int soft_read(unsigned sector,unsigned char *dst) {
    for(unsigned tries=0;tries<3;tries++){
        if(read_block(sector,dst))return 1;
        feed();clocks(128);
        if(!ready())break;
    }
    return 0;
}
#ifdef SD_UPDATE
/* DAT0 is driven only from the start bit to the end bit of one block.
 * Release the bus before the card returns its five-bit CRC status. */
static void data_bit(unsigned bit) {
    if (bit&1) DOUT_SET=DAT;
    else DOUT_CLR=DAT;
    tick();
}
int soft_write(unsigned sector,const unsigned char *src) {
    if (!selected_rca || !ready() || !command(24,sector,48) ||
        (response&0xfdffe008)) return 0;
    clocks(12);
    uint16_t crc=0;
    DOUT_SET=DAT;
    OUTPUT=DAT;
    data_bit(0);
    for (unsigned i=0;i<512;i++) {
        unsigned byte=src[i];
        crc^=byte<<8;
        for (int j=7;j>=0;j--) {
            data_bit(byte>>j);
            crc=(crc<<1)^((crc&0x8000)?0x1021:0);
        }
        if (!(i&127)) feed();
    }
    for (int j=15;j>=0;j--) data_bit(crc>>j);
    data_bit(1);
    INPUT=DAT;
    unsigned n=0;
    while (tick()&DAT) if (++n==64) return 0;
    unsigned status=0;
    for (int i=0;i<4;i++) status=(status<<1)|!!(tick()&DAT);
    clocks(8);
    if (!ready() || status!=5) return 0;
    for (int attempt=0;attempt<100;attempt++) {
        feed();
        if (!command(13,selected_rca,48) || (response&0xfdffe008)) return 0;
        if ((response&0x1f00)==0x900) return 1;
        clocks(64);
    }
    return 0;
}
#endif
