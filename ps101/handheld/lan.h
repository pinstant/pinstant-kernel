/* Single-threaded lwIP port. Run from both Home and the engine input pump. */
#include "lwip/init.h"
#include "lwip/dhcp.h"
#include "lwip/etharp.h"
#include "lwip/timeouts.h"
#include "lwip/tcp.h"
#include "netif/ethernet.h"
static struct netif wlan;
static unsigned online,started,clock_last,clock_ms,rng,tx_count,rx_count,tx_pending,last_ip;
static int initialised;
u32_t sys_now(void){
    unsigned ticks=RADIO_TIME-clock_last,ms=ticks/13000;
    clock_last+=ms*13000;
    return clock_ms+=ms;
}
uint32_t net_rand(void){
    rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
    return rng;
}
void net_platform_diag(const char *msg){debug_line(msg);}
void net_platform_assert(const char *m,const char *f,int l){
    debug_line("LWIP ASSERT");debug_line(m);
    for(;;){} /* watchdog */
}
static err_t link_send(struct netif *net,struct pbuf *p){
    byte frame[1514];
    if(!authorised||p->tot_len<14+ETH_PAD_SIZE||p->tot_len>sizeof frame+ETH_PAD_SIZE)return ERR_IF;
    unsigned n=p->tot_len-ETH_PAD_SIZE;
    if(pbuf_copy_partial(p,frame,n,ETH_PAD_SIZE)!=n)return ERR_IF;
    unsigned start=RADIO_TIME;
    do{
        unsigned done=(REG(HIF(0x20))>>8)&255;
        (void)REG(HIF(0x24));
        tx_pending=done<tx_pending?tx_pending-done:0;
        if(tx_pending<6)break;
        if(RADIO_TIME-start>130000)return ERR_MEM;
    }while(1);
    if(ethernet_send(frame,n,0))return ERR_IF;
    tx_count++;tx_pending++;
    return ERR_OK;
}
static err_t wlan_init(struct netif *net){
    net->name[0]='w';net->name[1]='l';
    memcpy(net->hwaddr,station_cfg.mac,6);
    net->hwaddr_len=6;net->mtu=1500;
    net->flags=NETIF_FLAG_BROADCAST|NETIF_FLAG_ETHARP|NETIF_FLAG_ETHERNET;
    net->output=etharp_output;net->linkoutput=link_send;
    netif_set_hostname(net,"pinstant-ps101");
    return ERR_OK;
}
static void ethernet_rx(byte *p,unsigned len){
    if(len<14||len>1514)return;
    if(p[12]==0x88&&p[13]==0x8e){receive_ethernet(p,len);return;}
    if(p[12]!=8||(p[13]!=0&&p[13]!=6))return;
    rx_count++;
    struct pbuf *b=pbuf_alloc(PBUF_RAW,len+ETH_PAD_SIZE,PBUF_POOL);
    if(!b)return;
    if(pbuf_take_at(b,p,len,ETH_PAD_SIZE)!=ERR_OK||wlan.input(b,&wlan)!=ERR_OK)pbuf_free(b);
}
#include "devtools.h"
static void link_report(void){
    char msg[60];
    snprintf(msg,sizeof msg,"NET tx=%u rx=%u pending=%u",tx_count,rx_count,tx_pending);debug_line(msg);
    if(online&&dhcp_supplied_address(&wlan)){
        snprintf(msg,sizeof msg,"IP %s",ip4addr_ntoa(netif_ip4_addr(&wlan)));debug_line(msg);
    }
}
static struct station_config pending;
static unsigned received,until;
void network_stop(void){
    received=0;wc_wipe(&pending,sizeof pending);
    if(online){
        dev_stop();
        dhcp_stop(&wlan);dhcp_cleanup(&wlan);
        netif_set_link_down(&wlan);netif_set_down(&wlan);netif_remove(&wlan);
        online=0;
        end_security();wlan_off();conn_finish(3);
    }
    wc_wipe(&station_cfg,sizeof station_cfg);wc_wipe(&sta,sizeof sta);
    debug_line("WIFI OFF");
}
static void network_start(void){
    memset(&sta,0,sizeof sta);
    tx_count=rx_count=tx_pending=last_ip=0;
    debug_line("WIFI START");
    wifi_test();
    wc_wipe(station_cfg.pmk,32);
    if(!authorised){network_stop();return;}
    clock_last=RADIO_TIME;
    memcpy(&rng,station_cfg.entropy+24,4);rng|=1;
    if(!initialised){lwip_init();initialised=1;}
    memset(&wlan,0,sizeof wlan);
    if(!netif_add(&wlan,0,0,0,0,wlan_init,ethernet_input)){
        end_security();wlan_off();conn_finish(3);network_stop();return;
    }
    online=1;started=sys_now();
    netif_set_default(&wlan);netif_set_up(&wlan);netif_set_link_up(&wlan);
    if(dhcp_start(&wlan)!=ERR_OK){network_stop();return;}
    debug_line("DHCP START");
}
void network_poll(void){
    if(received&&expired(until)){wc_wipe(&pending,sizeof pending);received=0;}
    if(!online)return;
    dev_poll();
    for(int i=0;i<48&&authorised;i++){
        int n=receive_wifi();
        if(n<=0)break;
        byte *p=(void*)rx_data;
        unsigned off=12+(p[4]&3);
        if((p[2]&3)==0&&n>=off+14)ethernet_rx(p+off,n-off);
        if((p[2]&3)==1&&p[4]==0x1b)debug_line("BEACON TIMEOUT");
        if((p[2]&3)==3&&n>=off+26&&(p[off]==0xc0||p[off]==0xa0)&&
           !memcmp(p+off+10,sta.ap,6))authorised=0;
    }
    if(!authorised){debug_line("LINK LOST");network_stop();return;}
    sys_check_timeouts();
    if(dhcp_supplied_address(&wlan)){
        unsigned ip=netif_ip4_addr(&wlan)->addr;
        if(last_ip!=ip){last_ip=ip;dev_start();link_report();}
    }else if(last_ip||sys_now()-started>30000){
        debug_line("DHCP TIMEOUT");link_report();network_stop();
    }
}
/* Fixed 4-byte CDC records. Reject incomplete or out-of-order provisioning. */
void network_usb(const byte *p){
    unsigned index=p[0];
    if(index==253){link_report();return;}
    if(index==252){network_stop();return;}
    if(online||ps101_survey)return;
    if(index==254){
        received=1;until=deadline_ms(6000);wc_wipe(&pending,sizeof pending);
        debug_line("WIFI CONFIG");return;
    }
    if(!received)return;
    byte *bytes=(byte*)&pending;
    if(index==received-1&&index<sizeof pending/2){
        memcpy(bytes+2*index,p+1,2);received++;return;
    }
    if(index==255&&received==1+sizeof pending/2&&pending.length&&pending.length<=32&&
       (pending.mac[0]&3)==2&&crc16(bytes,sizeof pending)==le16(p+1)){
        station_cfg=pending;wc_wipe(&pending,sizeof pending);received=0;
        network_start();return;
    }
    received=0;wc_wipe(&pending,sizeof pending);debug_line("CONFIG ERROR");
}
static void connected_panel(void){
    unsigned last=~0u,shown=~0u;
    while(online){
        feed();input_frame(0);
        if(!online)break;
        if(shown!=last_ip){
            shown=last_ip;
            unsigned char *old=fb;unsigned h=height;
            fb=(unsigned char*)canvas;height=360;
            fillRect(0,0,640,360,0x101727);
            drawStringAA("Wi-Fi",28,19,0xf5faff,4);
            drawStringAA("WPA2    /    2.4 GHz",379,28,0x64e8c6,2);
            char name[33]={0};
            for(int i=0;i<station_cfg.length;i++){byte c=station_cfg.name[i];name[i]=c>=32&&c<127?c:'?';}
            drawStringAA(name,30,99,0xf5faff,2);
            drawStringAA(last_ip?ip4addr_ntoa(netif_ip4_addr(&wlan)):"Getting IP address...",30,148,0x64e8c6,3);
            drawStringAA("A   Disconnect      B   Back",28,319,0xb8c8de,2);
            fb=old;height=h;pgl_soft_present(canvas,640,360);
        }
        unsigned mask=held_buttons(),edge=mask&~last;last=mask;
        if(edge&16){network_stop();break;}
        if(edge&32)break;
    }
    while(held_buttons()&48){feed();input_frame(0);}
}
