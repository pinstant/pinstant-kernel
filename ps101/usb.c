/* Polled, device-only MUSB, full speed. 1209:0001 is a shared private
 * test ID only. See https://pid.codes/1209/0001/ . Never ship this ID. */
#include "board.h"
#define B(n) (*(volatile uint8_t *)(0x11200000u+(n)))
#define H(n) (*(volatile uint16_t *)(0x11200000u+(n)))
#define PHY(n) B(0x10800+(n))
#define INDEX B(14)
#define CSR H(18)
#define COUNT H(24)
#define EP0 B(32)
#define FIFO1 B(36)
static const uint8_t device[]={18,1,0,2,2,2,0,64,9,18,1,0,0,1,0,1,2,1};
static const uint8_t config[]={
    9,2,67,0,2,1,0,0x80,50,
    9,4,0,0,1,2,2,1,0,
    5,36,0,0x10,1, 5,36,1,0,1, 4,36,2,2, 5,36,6,0,1,
    7,5,0x82,3,16,0,16,
    9,4,1,0,2,10,0,0,0,
    7,5,1,2,64,0,0, 7,5,0x81,2,64,0,0
};
_Static_assert(sizeof config==67,"wrong config");
static const uint8_t lang[]={4,3,9,4};
static const uint8_t name[]={18,3,'P',0,'i',0,'n',0,'s',0,'t',0,'a',0,'n',0,'t',0};
static const uint8_t serial[]={18,3,'P',0,'S',0,'1',0,'0',0,'1',0,'S',0,'D',0,'1',0};
static uint8_t coding[]={0,0xc2,1,0,0,0,8};
static uint8_t configured, pending, set_line;
static unsigned remaining;
static const uint8_t *next;
extern void cancel_upload(void);
static void reset(void) {
    configured=pending=set_line=remaining=0;
    cancel_upload();
    B(0)=0;
    INDEX=0; CSR=0x100;
    INDEX=1;
    H(16)=64; H(20)=64;
    B(98)=3; B(99)=3;
    H(100)=16; H(102)=8;
    H(22)=0x90; CSR=0x48;
    INDEX=2; H(16)=16; B(98)=1; H(100)=24; CSR=0x48;
    INDEX=0;
}
static void pkt(void) {
    unsigned n=remaining>64 ? 64 : remaining;
    for (unsigned i=0;i<n;i++) EP0=*next++;
    remaining-=n;
    CSR=remaining ? 2 : 10;
}
static void reply(const uint8_t *data,unsigned length,unsigned requested) {
    CSR=64;
    next=data;
    remaining=length<requested ? length : requested;
    pkt();
}
static void setup(void) {
    unsigned count=COUNT&127;
    if (set_line && count==7) {
        for (int i=0;i<7;i++) coding[i]=EP0;
        set_line=0; CSR=72; return;
    }
    if (count!=8) { CSR=count ? 96 : 72; return; }
    uint8_t q[8];
    for(int i=0;i<8;i++) q[i]=EP0;
    unsigned key=(q[0]<<8)|q[1],len=q[6]+(q[7]<<8);
    static const uint8_t zero[2]={0,0};
    switch (key) {
    case 0x8006:
        switch (q[3]) {
        case 1: reply(device,sizeof device,len);return;
        case 2: reply(config,sizeof config,len);return;
        case 3:
            if (!q[2]) {reply(lang,sizeof lang,len);return;}
            if (q[2]==1) {reply(name,sizeof name,len);return;}
            if (q[2]==2) {reply(serial,sizeof serial,len);return;}
        }
        break;
    case 0x0005: pending=q[2]|128; CSR=72;return;
    case 0x0009: configured=q[2]==1; CSR=72;return;
    case 0x8008: reply(&configured,1,len);return;
    case 0x810a: reply(zero,1,len);return;
    case 0x8000: case 0x8100: case 0x8200: reply(zero,2,len);return;
    case 0x2120: if (len==7) {set_line=1;CSR=64;return;} break;
    case 0xa121: reply(coding,7,len);return;
    case 0x2122: case 0x2123: case 0x010b: case 0x0201: CSR=72;return;
    }
    CSR=96;
}
void usb_init(void) {
    REG(0x10209220)|=1u<<26;
    REG(0x10000060)&=~(1u<<23);
    REG(0x10003010)=1u<<10;
    delay(40000);
    B(1)=0;
    PHY(0x1d)&=~0x10;
    PHY(0x6b)&=~4; PHY(0x6e)&=~1;
    PHY(0x68)&=~0xf4; PHY(0x69)&=~0x3c; PHY(0x6a)&=~0xbe;
    PHY(0x1a)=(PHY(0x1a)&~0x80)|0x10;
    delay(1000000);
    PHY(0x6c)=(PHY(0x6c)&~0x10)|0x2e;
    PHY(0x6d)|=0x3e;
    H(6)=H(8)=0; B(11)=0;
    delay(8000000);
    reset();
    B(10)=255; H(2)=H(4)=65535;
    B(1)=0x41;
}
static unsigned events;
static void poll(void) {
    uint8_t bus=B(10);
    if (bus) B(10)=bus;
    uint16_t tx=H(2),rx=H(4);
    if (tx) H(2)=tx;
    if (rx) H(4)=rx;
    if (bus&4) {reset();events++;return;}
    INDEX=0;
    unsigned status=CSR;
    if (status&4) {CSR=0;remaining=set_line=0;}
    if (status&16) {CSR=128;remaining=set_line=0;}
    if (tx&1) {
        if (pending) {B(0)=pending&127;pending=0;}
        if (remaining && !(CSR&2)) {pkt();return;}
    }
    if (CSR&1) setup();
}
unsigned usb_status(void) {
    return (events<<24)|(B(0)<<16)|(B(1)<<8)|configured;
}
int usb_read(uint8_t *buf) {
    poll();
    if (!configured) return 0;
    INDEX=1;
    if (!(H(22)&1)) return 0;
    unsigned n=COUNT;
    if (n>64) {H(22)=0x90;cancel_upload();return 0;}
    for (unsigned i=0;i<n;i++) buf[i]=FIFO1;
    H(22)=0;
    return n;
}
void message(const char *text) {
    for (unsigned i=0;i<200000;i++) {
        poll();
        if (!configured) return;
        INDEX=1;
        if (CSR&1) continue;
        for (int n=0;n<60 && *text;n++) FIFO1=*text++;
        FIFO1=10;
        CSR=1;
        return;
    }
}
