#include "board.h"
#include "draw.h"
#ifdef WIFI_TEST
#include "wifi.h"
#endif
#ifdef MFG_TEST
#include "mfg.h"
#endif
#define KP(n) (*(volatile unsigned short *)(0x10011000u+(n)))
static unsigned timer(void) {return REG(0x10008028);}
static void sample(unsigned *s) {
    for (int i=0;i<5;i++) s[i]=KP(4+4*i);
    for (int i=0;i<11;i++) s[5+i]=REG(0x10005500+16*i)&65535;
}
static void probe(void) {
    const char *names[]={"UP","DOWN","LEFT","RIGHT","A","B","X","Y","START","SELECT","L1","R1"};
    unsigned base[16],s[16],bits[16];
    static unsigned unstable[16];
    line(2,"HANDS OFF");
    sample(base);
    unsigned t=timer();
    for(unsigned k=0;k<2000000 && timer()-t<26000000;k++){
        if(!(k&511))feed();
        sample(s);
        for(int i=0;i<16;i++)unstable[i]|=s[i]^base[i];
    }
    for (unsigned j=0;j<12;j++) {
        for (int i=0;i<16;i++) bits[i]=65535&~unstable[i];
        line(2,"HOLD BUTTON");
        line(3,names[j]);
        unsigned start=timer();
        unsigned measured=0;
        for (unsigned iter=0;timer()-start<26000000 && iter<2000000;iter++) {
            if (!(iter&511)) feed();
            sample(s);
            if (timer()-start>15600000){
                measured++;
                for(int i=0;i<16;i++) bits[i]&=s[i]^base[i];
            }
        }
        for(int i=0;i<16;i++) if(measured && bits[i]) {
            value(5,"BITS",i<<16|bits[i]);
            value(6,"IDLE",i<<16|base[i]);
        }
        line(2,"RELEASE");
        start=timer();
        for(unsigned i=0;timer()-start<9100000 && i<2000000;i++) if (!(i&8191)) feed();
    }
}
void run(void) {
#ifdef WIFI_TEST
    wifi_test();return;
#endif
#ifdef MFG_TEST
    gpu_test();return;
#endif
#ifdef GPU
    {
    unsigned a=REG(0x1000660c),b=REG(0x10006610),mux=REG(0x10000050);
    value(1,"SPM",a);
    value(2,"SPM2",b);
    value(3,"MFG PWR",REG(0x10006214));
    value(4,"MUX",mux);
    if(!(a&b&16) || (mux&0x800000)){line(5,"DOMAIN OFF");return;}
    unsigned gate=REG(0x13000000);
    value(5,"GATE",gate);
    if(gate&1)return;
    value(6,"GP VERSION",REG(0x1304006c));
    value(7,"PP VERSION",REG(0x13049000));
    return;
    }
#endif
#ifdef PANEL
    /* Read only the overlay fields. Do not alter the live display pipeline. */
    unsigned ovl=0x14007000;
    value(1,"OVL",REG(ovl+0xc));
    value(2,"ROI",REG(ovl+0x20));
    value(3,"LAYERS",REG(ovl+0x2c));
    for(unsigned i=0;i<4;i++){
        unsigned a=ovl+0x30+i*0x20;
        if(!(REG(ovl+0x2c)&(1u<<i)))continue;
        value(4,"LAYER",i);
        value(5,"FORMAT",REG(a));
        value(6,"KEY",REG(a+4));
        value(7,"SIZE",REG(a+8));
        value(8,"OFFSET",REG(a+12));
        value(9,"ADDR",REG(a+16));
        value(10,"STRIDE",REG(a+20));
    }
    return;
#endif
    display(0,"PS101 / PROFILE");
    REG(0x10008020)=0;REG(0x10008024)=0;REG(0x10008020)=0x31;
    value(1,"KP",KP(0x24));
    KP(0x24)=1;
#ifdef DPAD
    /* Confirm a mapping independently of the dashboard and USB input.
       Ignore contacts shorter than 80 ms and wait for each release. */
    const char *directions[]={"DOWN","UP","LEFT","RIGHT","DOWN"};
    line(2,"RELEASE ALL");
    unsigned began=timer(),stable=began,previous=~0u,index=0,release=1;
    while(timer()-began<13u*1000000*50){
        feed();
        unsigned key=0;
        for(unsigned r=0;r<5;r++){
            unsigned bits=~KP(4+4*r)&(r==4?255:65535);
            if(bits)key=(key|| (bits&(bits-1)))?~0u:((r<<16)|bits);
        }
        if(key!=previous){previous=key;stable=timer();continue;}
        if(timer()-stable<1040000)continue;
        if(release&&!key){
            if(index==5){line(2,"DONE");return;}
            line(2,"HOLD D-PAD");line(3,directions[index]);release=0;
        }else if(!release&&key&&key!=~0u){
            value(5,"BITS",key);line(2,"RELEASE");index++;release=1;
        }
    }
    line(2,"TIMEOUT");
    return;
#endif
    unsigned a=timer();
    delay(200000);
    value(4,"TIMER",timer()-a);
    unsigned colors[]={0,0xff,0xff00,0xff0000,0xff000000,0xffffffff,0x80808080};
    for(int i=0;i<7;i++) fillRect(i*45,148,45,72,colors[i]);
    for(int i=0;i<16;i++) {
        unsigned s[16];sample(s);
        value(6,"BASE",i<<16|s[i]);
    }
#ifdef BUTTONS
    probe();
    line(2,"COLOR CHECK");
    line(3,"PHOTO NOW");
    unsigned t=timer();
    for(unsigned i=0;timer()-t<104000000 && i<120000000;i++) if(!(i&8191))feed();
#else
    line(2,"COLOR CHECK");
    for(int i=0;i<12;i++) {feed();delay(2000000);}
#endif
}
