// SPDX-License-Identifier: GPL-2.0-or-later
// PCNET001, one authenticated request per connection. See tools/pinctl/pc.py.
// The executable is public data. Authentication covers its length and SHA-256.
#include "network.h"
#include "../src/lib/sha256.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/sys.h"
#include "lwip/timeouts.h"
#include <string.h>
#include <stdio.h>

enum { STATUS, TRIAL, CONFIRM, REVERT };
#ifdef PIN_DASH_CARTS
#include "../cart/shelf.h"
enum { CART_COMMAND=8 };
#endif
#ifdef PIN_LIBRARY
enum { CART_PUT=4,CART_HOME,CART_FIRST,CART_SECOND };
extern unsigned library_state(void);
extern int library_accept(const void *,unsigned),library_choose(unsigned);
#endif
struct hello {
    char magic[8];
    uint8_t nonce[32], hash[32];
    uint32_t flags, generation;
    uint8_t mac[32];
};
struct request {
    uint32_t op, size;
    uint8_t hash[32], mac[32];
};
_Static_assert(sizeof(struct hello)==112 && sizeof(struct request)==72,"PCNET001 layout");
static EFI_BOOT_SERVICES *bs;
static struct pc_boot *boot;
static struct tcp_pcb *listener,*peer;
static uint8_t secret[32];
static int home;
static unsigned serial;
static struct {
    struct hello hello;
    struct request req;
    uint32_t header, used, last;
    void *buffer;
    sha256_ctx sha;
} rx;
static struct udp_pcb *discovery;
static int switching;
static uint32_t sent_at;

static int equal(const uint8_t *a,const uint8_t *b){
    unsigned diff=0;
    for(int i=0;i<32;i++)diff|=a[i]^b[i];
    return !diff;
}
static void mac(const void *a,size_t na,const void *b,size_t nb,uint8_t out[32]){
    uint8_t pad[64],digest[32];
    sha256_ctx c;
    for(int i=0;i<64;i++)pad[i]=0x36^(i<32?secret[i]:0);
    sha256_init(&c);sha256_update(&c,pad,64);
    sha256_update(&c,a,na);
    if(nb)sha256_update(&c,b,nb);
    sha256_final(&c,digest);
    for(int i=0;i<64;i++)pad[i]^=0x36^0x5c;
    sha256_init(&c);sha256_update(&c,pad,64);sha256_update(&c,digest,32);sha256_final(&c,out);
}
static void reset(void *arg,err_t reason){
    if(rx.buffer)bs->FreePool(rx.buffer);
    memset(&rx,0,sizeof rx);
    peer=NULL;
}
static err_t disconnect(int abort){
    struct tcp_pcb *pcb=peer;
    tcp_recv(pcb,NULL);tcp_err(pcb,NULL);
    reset(NULL,ERR_OK);
    if(!abort&&tcp_close(pcb)==ERR_OK)return ERR_OK;
    tcp_abort(pcb);
    return ERR_ABRT;
}
static int send_response(const char *message){
    uint8_t response[64]={0};
    if(strlen(message)>32)message="RESPONSE_TOO_LONG";
    memcpy(response,message,strlen(message));
    mac(rx.hello.nonce,32,response,32,response+32);
    if(tcp_write(peer,response,sizeof response,TCP_WRITE_FLAG_COPY)!=ERR_OK)return 0;
    tcp_output(peer);
    return 1;
}
static err_t finish(const char *message){
    return disconnect(!send_response(message));
}
static int valid_efi(const uint8_t *image,unsigned n){
    if(n<4096||image[0]!='M'||image[1]!='Z')return 0;
    uint32_t off;
    memcpy(&off,image+60,4);
    if(off>n-128||memcmp(image+off,"PE\0\0\x64\x86",6)||
       image[off+24]!=11||image[off+25]!=2||
       image[off+92]!=10||image[off+93]!=0)return 0;
    for(unsigned i=0;i+sizeof PC_IMAGE_TAG<=n;i++)
        if(image[i]=='P'&&!memcmp(image+i,PC_IMAGE_TAG,sizeof PC_IMAGE_TAG))return 1;
    return 0;
}
static err_t command(void){
    struct request *r=&rx.req;
    uint8_t tag[32];
    mac(rx.hello.nonce,32,r,40,tag);
    if(!equal(tag,r->mac))return disconnect(1);
    if(r->op==STATUS)return finish("OK");
#ifdef PIN_DASH_CARTS
    if(r->op==CART_COMMAND){
        if(!boot->ready||(!home&&!shelf_active()))return finish("BUSY");
        if(!r->size||r->size>PCART_MAX)return finish("BAD_SIZE");
        if(EFI_ERROR(bs->AllocatePool(EfiLoaderData,r->size,&rx.buffer)))return finish("NO_MEMORY");
        sha256_init(&rx.sha);
        if(!send_response("READY"))return disconnect(1);
        return ERR_OK;
    }
#endif
#ifdef PIN_LIBRARY
    if(!home||!boot->ready)return finish("BUSY");
    if(r->op==CART_PUT){
        if(r->size<32 || r->size>16384)return finish("BAD_SIZE");
        if(EFI_ERROR(bs->AllocatePool(EfiLoaderData,r->size,&rx.buffer)))return finish("NO_MEMORY");
        sha256_init(&rx.sha);
        if(!send_response("READY"))return disconnect(1);
        return ERR_OK;
    }
    if(r->op>=CART_HOME && r->op<=CART_SECOND && !r->size && equal(r->hash,boot->hash))
        return finish(library_choose(r->op-CART_HOME)?"SELECTED":"UNAVAILABLE");
#endif
#ifdef PIN_CART_TRIAL
    /* Never accept firmware deployment or confirmation in a RAM cart trial. */
    if(r->op!=REVERT)return finish("TRIAL_ONLY");
#endif
    if(!home||!boot->ready)return finish("BUSY");
    if(r->op==TRIAL){
        if(boot->trial)return finish("TRIAL_ACTIVE");
        if(r->size<4096||r->size>PC_MAX_IMAGE)return finish("BAD_SIZE");
        if(EFI_ERROR(bs->AllocatePool(EfiLoaderData,r->size,&rx.buffer)))return finish("NO_MEMORY");
        sha256_init(&rx.sha);
        if(!send_response("READY"))return disconnect(1);
        return ERR_OK;
    }
    if(!boot->trial||!equal(r->hash,boot->hash))return finish("WRONG_TRIAL");
    if(r->op==CONFIRM)return finish(boot->confirm()?"CONFIRMED":"USB_WRITE_FAILED");
    if(r->op==REVERT){
        boot->revert=1;switching=1;sent_at=sys_now();
        return finish("REVERTING");
    }
    return finish("UNKNOWN");
}
static err_t receive(void *arg,struct tcp_pcb *pcb,struct pbuf *pb,err_t err){
    if(!pb)return disconnect(0);
    unsigned n=pb->tot_len;
    err_t result=ERR_OK;
    tcp_recved(pcb,n);
    rx.last=sys_now();
    if(!rx.buffer){
        if(n>sizeof rx.req-rx.header)result=disconnect(1);
        else{
            pbuf_copy_partial(pb,(uint8_t*)&rx.req+rx.header,n,0);
            rx.header+=n;
            if(rx.header==sizeof rx.req)result=command();
        }
    }else if((!home&&rx.req.op==TRIAL)||n>rx.req.size-rx.used)result=disconnect(1);
    else{
        uint8_t *dest=(uint8_t*)rx.buffer+rx.used;
        pbuf_copy_partial(pb,dest,n,0);
        sha256_update(&rx.sha,dest,n);
        rx.used+=n;
        if(rx.used==rx.req.size){
            uint8_t hash[32];sha256_final(&rx.sha,hash);
            if(!equal(hash,rx.req.hash))result=finish("BAD_DIGEST");
#ifdef PIN_DASH_CARTS
            else if(rx.req.op==CART_COMMAND)result=finish(shelf_command(rx.buffer,rx.used));
#endif
#ifdef PIN_LIBRARY
            else if(rx.req.op==CART_PUT)
                result=finish(library_accept(rx.buffer,rx.used)?"LOADED":"REJECTED");
#endif
            else if(!valid_efi(rx.buffer,rx.used))result=finish("BAD_IMAGE");
            else{
                boot->next=rx.buffer;
                boot->next_size=rx.used;
                memcpy(boot->next_hash,hash,32);
                rx.buffer=NULL;
                switching=1;sent_at=sys_now();
                result=finish("STARTING");
            }
        }
    }
    pbuf_free(pb);
    return result;
}
static int local(const ip_addr_t *addr){
    struct netif *iface=ip_current_input_netif();
    return iface&&!ip4_addr_isany_val(*netif_ip4_addr(iface))&&
        ip4_addr_netcmp(ip_2_ip4(addr),netif_ip4_addr(iface),netif_ip4_netmask(iface));
}
// Paired discovery never enumerates hosts. Only answer an authenticated
// request from this interface's IPv4 subnet, returning the same packet size.
static void discover(void *arg,struct udp_pcb *pcb,struct pbuf *pb,const ip_addr_t *src,u16_t port){
    uint8_t msg[56],tag[32];
    ip_addr_t addr=*src;
    int ok=pb->tot_len==sizeof msg&&pbuf_copy_partial(pb,msg,sizeof msg,0)==sizeof msg;
    pbuf_free(pb);
    if(!ok||!local(&addr)||memcmp(msg,"PCFIND01",8))return;
    mac(msg,24,NULL,0,tag);
    if(!equal(tag,msg+24))return;
    memcpy(msg,"PCHERE01",8);
    mac(msg,24,NULL,0,msg+24);
    struct pbuf *reply=pbuf_alloc(PBUF_TRANSPORT,sizeof msg,PBUF_RAM);
    if(!reply)return;
    if(pbuf_take(reply,msg,sizeof msg)==ERR_OK)
        udp_sendto_if(pcb,reply,&addr,port,ip_current_input_netif());
    pbuf_free(reply);
}
static err_t accept_client(void *arg,struct tcp_pcb *pcb,err_t err){
    if(!pcb)return ERR_VAL;
    if(peer||switching||!local(&pcb->remote_ip)){tcp_abort(pcb);return ERR_ABRT;}
    peer=pcb;tcp_err(pcb,reset);tcp_recv(pcb,receive);
    tcp_nagle_disable(pcb);
    rx.last=sys_now();
    struct hello *h=&rx.hello;
    memcpy(h->magic,"PCNET001",8);
    // Per-connection challenge. The key, clock, DHCP RNG and monotonically
    // increasing sequence prevent replay of a captured upload or confirmation.
    uint64_t entropy[4]={__builtin_readcyclecounter(),++serial,net_rand(),net_rand()};
    mac("nonce",5,entropy,sizeof entropy,h->nonce);
    memcpy(h->hash,boot->hash,32);
    h->flags=(boot->ready?1:0)|(boot->trial?2:0)|(home?0:4)|pc_store_flags();
#ifdef PIN_DASH_CARTS
    h->flags|=64;
#endif
#ifdef PIN_LIBRARY
    h->flags|=128u|(library_state()<<8);
#endif
    h->generation=boot->generation;
    mac(h,80,NULL,0,h->mac);
    if(tcp_write(peer,h,sizeof *h,TCP_WRITE_FLAG_COPY)!=ERR_OK)return disconnect(1);
    tcp_output(peer);
    return ERR_OK;
}
int deploy_start(struct pc_boot *state,EFI_BOOT_SERVICES *services,const uint8_t key[32]){
    boot=state;bs=services;
    memcpy(secret,key,32);
    struct tcp_pcb *pcb=tcp_new();
    if(!pcb)return 0;
    if(tcp_bind(pcb,IP_ADDR_ANY,7801)!=ERR_OK){tcp_abort(pcb);return 0;}
    listener=tcp_listen(pcb);
    if(!listener){tcp_abort(pcb);return 0;}
    tcp_accept(listener,accept_client);
    discovery=udp_new();
    if(discovery&&udp_bind(discovery,IP_ADDR_ANY,7801)==ERR_OK)udp_recv(discovery,discover,NULL);
    return 1;
}
void deploy_stop(void){
    if(peer)disconnect(1);
    if(listener)tcp_close(listener);
    if(discovery)udp_remove(discovery);
    memset(secret,0,sizeof secret);
}
int deploy_poll(int dashboard){
    home=dashboard;
    if(peer&&sys_now()-rx.last>15000u)disconnect(1);
    return switching&&sys_now()-sent_at>350u;
}
int lan_busy(void){return switching||rx.buffer!=NULL;}
const char *lan_progress(void){
    static char info[48];
    if(switching)return "Switching builds...";
    if(!rx.buffer)return NULL;
    snprintf(info,sizeof info,"Receiving update   %u%%",(unsigned)(rx.used*100ULL/rx.req.size));
    return info;
}
