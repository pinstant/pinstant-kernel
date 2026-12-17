/* PS101 adapter for the shared WPA2-Personal state machine. */
#include "wifi_crypto.h"
static int authorised;
static unsigned nonce_counter;
static void random_bytes(byte *dst,unsigned len) {
    unsigned ctr=++nonce_counter;
    wc_prf(station_cfg.entropy,32,"PS101 station nonce",(byte*)&ctr,sizeof ctr,dst,len);
}
static int ethernet_send(const byte *p,unsigned n,int key){
    if(n<14||n>1514||(!key&&!authorised))return -1;
    unsigned words[384]={0};
    byte *h=(byte*)words;
    set16(h,n+16);h[2]=14;h[3]=key?16:4;h[4]=14;
    h[5]=key?64:0;h[11]=32;h[13]=key?8:0;
    memcpy(h+16,p,n);
    send_hif(key?1:0,words,(n+19)&~3u);
    return 0;
}
static int wifi_tx_data(const byte *p,unsigned n){
    line(4,"WPA TX");
    return ethernet_send(p,n,1);
}
static int install_key(const byte *key,size_t n,int idx,int pair,const byte *rsc){
    if(n!=16||idx<0||idx>3)return -1;
    byte b[64]={1,pair,pair};
    if(pair)memcpy(b+4,sta.ap,6);else memset(b+4,255,6);
    b[11]=4;b[12]=idx;b[13]=n;
    memcpy(b+16,key,n);if(rsc)memcpy(b+48,rsc,8);
    hif_command(8,b,64);
    wc_wipe(b,sizeof b);
    return 0;
}
static unsigned deadline_ms(unsigned ms){return RADIO_TIME+ms*13000u;}
static int expired(unsigned until){return (int)(RADIO_TIME-until)>=0;}
static void wifi_wpa_connected(void){authorised=1;line(3,"WPA CONNECTED");}
static void wifi_wpa_failed(const char *msg){authorised=0;line(3,"WPA FAILED");}
#define PS101_WPA
#define roamed_to(a,b) 0
#define wlog(a,b) ((void)0)
#define snprintf(...) 0
#include "wifi_wpa.c"
#undef snprintf
#undef wlog
#undef roamed_to
#undef PS101_WPA
static void start_security(void){
    wifi_wpa_reset();authorised=0;
    memcpy(s.sta,station_cfg.mac,6);memcpy(s.pmk,station_cfg.pmk,32);
    s.armed=1;
    wifi_wpa_link(sta.ap,rsn,sizeof rsn);
}
static void receive_ethernet(byte *p,unsigned n){
    if(n<14)return;
    if(p[12]==0x88&&p[13]==0x8e){
        if(memcmp(p+6,sta.ap,6)||memcmp(p,station_cfg.mac,6))return;
        line(4,"WPA RX");
        eapol_rx(p,n);wifi_wpa_poll();
    }
}
static void end_security(void){
    wifi_wpa_reset();wc_wipe(q,sizeof q);
    wc_wipe(rx_data,sizeof rx_data);
    authorised=0;
}
