#include "board.h"
#include <string.h>
#include <stdio.h>
#include "../usb.c"
#include "profile.h"
#include "controls.h"
static unsigned locals;
static struct { unsigned row,bit,idle; } extra[23];
static uint16_t read_row(unsigned row) {
    return row<5?*(volatile uint16_t *)(0x10011004u+4*row):REG(0x10005500u+16*(row-5));
}
static void report_buttons(void) {
    for(unsigned i=0;i<16;i+=8){
        char buf[56];
        int off=snprintf(buf,sizeof buf,"ROWS %u",i);
        for(unsigned j=0;j<8;j++)off+=snprintf(buf+off,sizeof buf-off," %04x",read_row(i+j));
        message(buf);
    }
}
static unsigned sample_buttons(void) {
    unsigned mask=0;
    for(unsigned i=0;i<sizeof(pad)/sizeof(*pad);i++){
        unsigned row=pad[i].row;
        unsigned v=read_row(row);
        if((v^pad[i].idle)&pad[i].bit)mask|=1u<<pad[i].action;
    }
    for(unsigned i=0;i<23;i++)
        if(extra[i].bit && ((read_row(extra[i].row)^extra[i].idle)&extra[i].bit))
            mask|=1u<<i;
    return mask;
}
static int virt,attached,from_sd;
static unsigned current,sent;
extern unsigned network_pad(void);
extern void network_poll(void),network_usb(const uint8_t *),network_stop(void);
unsigned held_buttons(void){return current|locals|network_pad();}
static unsigned virt_rx,virt_count;
static const int keys[]={128,129,130,131,133,32,13,27,',','.','/','1','2','3','4','5','6','7','8',134,9,'y','n'};
extern void report_game(void);
extern void debug_control(unsigned);
static int update_request;
void cancel_upload(void) {current=0;update_request=0;}
#ifdef PIN_DASH_CARTS
extern int remote_in_dash(void),ps101_survey;
extern int ps101_update(int request,unsigned *events);
void dashboard_update_poll(void){
    int op=update_request;
    update_request=0;
    if(op && !ps101_survey && remote_in_dash()){
        current=0;
        ps101_update(op,&events);
    }
}
#endif
/* While the host is enumerating, service EP0 independently of the
 * dashboard frame rate. In particular, the new address must be set as
 * soon as the SET_ADDRESS status packet has gone out. */
static void enumerate_usb(unsigned ticks) {
    unsigned start=REG(0x10008028);
    while(!configured && REG(0x10008028)-start<ticks) {
        feed();
        poll();
    }
}
void input_init(int emu,int live) {
    virt=emu;
    attached=live;
    if(!emu && sizeof(pad)) *(volatile uint16_t *)0x10011024u=1;
    if(live)configured=1; /* reuse the monitor's configured USB device */
    if(!emu&&!live){
        from_sd=attached=1;
        usb_init();
        enumerate_usb(2*PS101_TICKS);
    }
}
void debug_line(const char *s) {
    if(!attached) return;
    char buf[60];unsigned n=0;
    while(*s && n<59){if(*s!='\n' && *s!='\r')buf[n++]=*s;s++;}
    buf[n]=0;if(n) message(buf);
}
void input_frame(unsigned frame) {
    if(virt) {
        if(REG(0x87f00000)==0x51494e50u){
            while(!(REG(0x09000018)&16)){
                unsigned b=REG(0x09000000)&255;
                if(!virt_count){if(b=='K'){virt_count=1;virt_rx=0;}continue;}
                virt_rx|=b<<(8*(virt_count-1));
                if(++virt_count==4){current=virt_rx;virt_count=0;}
            }
            return;
        }
        current=frame>=60 && frame<85 ? 1 : 0;
        if(frame>=65 && frame<74)current|=16; /* fire for the PCM check */
        return;
    }
    locals=sample_buttons();
    network_poll();
    if(attached) {
        uint8_t buf[64];
        for(int i=0;i<8;i++){
            unsigned resets=events;
            int n=usb_read(buf);
            if(from_sd && resets!=events)enumerate_usb(PS101_TICKS);
            if(!n)break;
#ifdef PIN_DASH_CARTS
            if(n==4 && !memcmp(buf,"SDU",3) && remote_in_dash() && !ps101_survey){
                if(buf[3]=='?'||buf[3]=='1')update_request=buf[3];
                break;
            }
#endif
            for(int j=0;j+4<=n;j+=4){
                if(buf[j]=='K')current=buf[j+1]|buf[j+2]<<8|buf[j+3]<<16;
                if(buf[j]=='?')report_game();
                if(buf[j]=='W')network_usb(buf+j+1);
                if(from_sd)continue;
                if(buf[j]=='U' && buf[j+1]=='0' && buf[j+2]=='1' && buf[j+3]=='!'){network_stop();debug_control('U');}
                if(buf[j]=='G'&&buf[j+1]!='U')debug_control(buf[j+1]);
                if(buf[j]=='B')report_buttons();
                if(buf[j]=='M' && buf[j+1]<23) {
                    unsigned a=buf[j+1];
                    extra[a].row=buf[j+2]>>4;
                    extra[a].bit=1u<<(buf[j+2]&15);
                    extra[a].idle=buf[j+3]?extra[a].bit:0;
                }
            }
        }
    }
}
int plat_key_event(int *key,int *down) {
    unsigned changes=(held_buttons()^sent)&((1u<<(sizeof(keys)/sizeof(*keys)))-1);
    if(!changes)return 0;
    int index=__builtin_ctz(changes);
    sent^=1u<<index;
    *key=keys[index];*down=(sent>>index)&1;
    if(virt) {
        const char *m=*down?"INPUT DOWN\n":"INPUT UP\n";
        while(*m)REG(0x09000000)=*m++;
    }
    return 1;
}
