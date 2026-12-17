// SPDX-License-Identifier: GPL-2.0-or-later
// A polled EFI Simple Network Protocol adapter for Pinstant's lwIP port.
// No PCI register programming. Accept either of the HX 370's two LAN ports.
#include "network.h"
#include "lwip/init.h"
#include "lwip/dhcp.h"
#include "lwip/timeouts.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"
#include "../src/lib/sha256.h"
#include <stdio.h>
#include <string.h>

#define PORTS 2
#define TX 16
struct lan_port {
    struct netif iface;
    EFI_SIMPLE_NETWORK_PROTOCOL *snp;
    EFI_HANDLE handle;
    unsigned old_state, old_filters, pending;
    uint8_t tx[TX][1536];
};
static struct lan_port ports[PORTS];
static int count, fault, enabled;
static EFI_GUID snp_guid=EFI_SIMPLE_NETWORK_PROTOCOL_GUID;
static EFI_BOOT_SERVICES *bs;
static EFI_HANDLE owner;
static struct pc_boot *boot;
static const char *reason="Offline";
static char ip[48],build[48];
extern uint64_t pin_time_us(void);

uint32_t sys_now(void){return pin_time_us()/1000;}
uint32_t net_rand(void){
    static uint64_t x=0x28c7e8910fe3dULL;
    x^=__builtin_readcyclecounter();
    x^=x<<13;x^=x>>7;x^=x<<17;
    return (uint32_t)(x>>16);
}
void net_platform_assert(const char *msg,const char *file,int line){fault=1;}

static void reclaim(struct lan_port *p){
    for(int n=0;n<TX&&p->pending;n++){
        void *buf=NULL;
        if(EFI_ERROR(p->snp->GetStatus(p->snp,NULL,&buf))||!buf)return;
        for(int j=0;j<TX;j++)if(buf==p->tx[j])p->pending&=~(1u<<j);
    }
}

static err_t transmit(struct netif *iface,struct pbuf *pb){
    struct lan_port *p=iface->state;
    if(pb->tot_len>sizeof p->tx[0])return ERR_BUF;
    reclaim(p);
    int i=0;
    while(i<TX&&(p->pending&(1u<<i)))i++;
    if(i==TX)return ERR_MEM;
    if(pbuf_copy_partial(pb,p->tx[i],pb->tot_len,0)!=pb->tot_len)return ERR_BUF;
    EFI_STATUS s=p->snp->Transmit(p->snp,0,pb->tot_len,p->tx[i],NULL,NULL,NULL);
    if(EFI_ERROR(s))return s==EFI_NOT_READY?ERR_MEM:ERR_IF;
    p->pending|=1u<<i;
    return ERR_OK;
}
static err_t init_interface(struct netif *iface){
    struct lan_port *p=iface->state;
    iface->name[0]='p';iface->name[1]='c';
    iface->hostname="pinstant-pc";
    iface->mtu=1500;
    iface->hwaddr_len=6;
    memcpy(iface->hwaddr,p->snp->Mode->CurrentAddress.Addr,6);
    iface->flags=NETIF_FLAG_BROADCAST|NETIF_FLAG_ETHARP|NETIF_FLAG_ETHERNET;
    iface->output=etharp_output;
    iface->linkoutput=transmit;
    return ERR_OK;
}
static void release_port(struct lan_port *p){
    EFI_SIMPLE_NETWORK_PROTOCOL *s=p->snp;
    if(s->Mode->State==EfiSimpleNetworkInitialized){
        reclaim(p);
        if(p->old_state!=EfiSimpleNetworkInitialized || p->pending)s->Shutdown(s);
        if(p->old_state==EfiSimpleNetworkInitialized){
            if(s->Mode->State==EfiSimpleNetworkStarted)s->Initialize(s,0,0);
            UINT32 now=s->Mode->ReceiveFilterSetting;
            s->ReceiveFilters(s,p->old_filters&~now,now&~p->old_filters,FALSE,0,NULL);
        }
    }
    if(p->old_state==EfiSimpleNetworkStopped && s->Mode->State==EfiSimpleNetworkStarted)s->Stop(s);
    bs->CloseProtocol(p->handle,&snp_guid,owner,NULL);
    bs->ConnectController(p->handle,NULL,NULL,TRUE);
}
static int open_port(EFI_HANDLE handle,struct lan_port *p){
    EFI_SIMPLE_NETWORK_PROTOCOL *s;
    // Take the protocol exclusively while running. The firmware's MNP
    // consumer would otherwise drain our DHCP replies and TCP packets.
    if(EFI_ERROR(bs->OpenProtocol(handle,&snp_guid,(void **)&s,owner,NULL,
                                  EFI_OPEN_PROTOCOL_EXCLUSIVE)))return 0;
    p->handle=handle;p->snp=s;
    p->old_state=s->Mode->State;
    p->old_filters=s->Mode->ReceiveFilterSetting;
    if(s->Mode->State==EfiSimpleNetworkStopped&&EFI_ERROR(s->Start(s)))goto fail;
    if(s->Mode->State==EfiSimpleNetworkStarted&&EFI_ERROR(s->Initialize(s,0,0)))goto fail;
    if(s->Mode->State!=EfiSimpleNetworkInitialized||s->Mode->HwAddressSize!=6||
       s->Mode->MediaHeaderSize!=14||s->Mode->MaxPacketSize<1500)goto fail;
    UINT32 filters=EFI_SIMPLE_NETWORK_RECEIVE_UNICAST|EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST;
    if(EFI_ERROR(s->ReceiveFilters(s,filters,0,FALSE,0,NULL)) &&
       (s->Mode->ReceiveFilterSetting&filters)!=filters)goto fail;
    if(!netif_add(&p->iface,NULL,NULL,NULL,p,init_interface,ethernet_input))goto fail;
    netif_set_up(&p->iface);
    netif_set_link_up(&p->iface);
    if(dhcp_start(&p->iface)!=ERR_OK){netif_remove(&p->iface);goto fail;}
    return 1;
fail:
    release_port(p);
    return 0;
}
static void receive(struct lan_port *p){
    uint8_t frame[2048] __attribute__((aligned(16)));
    reclaim(p);
    for(int n=0;n<96;n++){
        UINTN len=sizeof frame;
        EFI_STATUS rc=p->snp->Receive(p->snp,NULL,&len,frame,NULL,NULL,NULL);
        if(EFI_ERROR(rc))return;
        if(len<14||len>1518)continue;
        struct pbuf *pb=pbuf_alloc(PBUF_RAW,len,PBUF_POOL);
        if(!pb)return;
        if(pbuf_take(pb,frame,len)!=ERR_OK||p->iface.input(pb,&p->iface)!=ERR_OK)pbuf_free(pb);
    }
}
static int read_key(uint8_t key[32]){
    EFI_GUID guid=EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    EFI_FILE_HANDLE vol,file;
    if(EFI_ERROR(bs->HandleProtocol(boot->device,&guid,(void **)&fs))||
       EFI_ERROR(fs->OpenVolume(fs,&vol)))return 0;
    int ok=0;
    if(!EFI_ERROR(vol->Open(vol,&file,PC_LAN_KEY,EFI_FILE_MODE_READ,0))){
        UINTN n=32;
        ok=!EFI_ERROR(file->Read(file,&n,key))&&n==32;
        file->Close(file);
    }
    vol->Close(vol);
    return ok;
}
// USB-first firmware need not have started the Ethernet drivers yet.
// Ask UEFI to bind its existing drivers to Ethernet controllers only.
static void connect_ethernet(void){
    EFI_GUID guid=EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles=NULL;
    UINTN n=0;
    if(EFI_ERROR(bs->LocateHandleBuffer(ByProtocol,&guid,NULL,&n,&handles)))return;
    for(UINTN i=0;i<n;i++){
        EFI_PCI_IO_PROTOCOL *pci;
        uint8_t type[2];
        if(!EFI_ERROR(bs->HandleProtocol(handles[i],&guid,(void **)&pci)) &&
           !EFI_ERROR(pci->Pci.Read(pci,EfiPciIoWidthUint8,10,2,type)) &&
           type[0]==0&&type[1]==2)bs->ConnectController(handles[i],NULL,NULL,TRUE);
    }
    bs->FreePool(handles);
}
void lan_init(EFI_HANDLE image,EFI_SYSTEM_TABLE *table,struct pc_boot *handoff){
    bs=table->BootServices;owner=image;boot=handoff;
    if(!boot){reason="Boot manager required";return;}
    connect_ethernet();
    UINTN n=0;
    EFI_HANDLE *handles=NULL;
    if(EFI_ERROR(bs->LocateHandleBuffer(ByProtocol,&snp_guid,NULL,&n,&handles))){
        reason="No UEFI Ethernet driver";
        return;
    }
    lwip_init();
    for(UINTN i=0;i<n&&count<PORTS;i++)if(open_port(handles[i],&ports[count]))count++;
    bs->FreePool(handles);
    if(!count){reason="Ethernet unavailable";return;}
    uint8_t key[32];
    enabled=read_key(key)&&deploy_start(boot,bs,key);
    memset(key,0,sizeof key);
    reason="Requesting address";
}
const char *lan_build(void){
    if(!boot)return "Standalone";
    char hex[65];
    sha256_hex(boot->hash,hex);hex[8]=0;
    snprintf(build,sizeof build,"%s   %s",boot->trial?"Trial":"Build",hex);
    return build;
}
const char *lan_status(void){
    if(fault)return "Network fault";
    if(!count)return reason;
    for(int i=0;i<count;i++){
        struct netif *iface=&ports[i].iface;
        if(!ip4_addr_isany_val(*netif_ip4_addr(iface))){
            ip4addr_ntoa_r(netif_ip4_addr(iface),ip,sizeof ip);
            return ip;
        }
    }
    return reason;
}
int lan_poll(int dashboard){
    if(boot&&dashboard&&!boot->ready){
        boot->ready=1;
        bs->SetWatchdogTimer(0,0,0,NULL);
    }
    if(!count||fault)return 0;
    if(enabled&&deploy_poll(dashboard))return 1;
    for(int i=0;i<count;i++){
        receive(&ports[i]);
        if(!netif_default && !ip4_addr_isany_val(*netif_ip4_addr(&ports[i].iface)))
            netif_set_default(&ports[i].iface);
    }
    sys_check_timeouts();
    return enabled&&deploy_poll(dashboard);
}
void lan_stop(void){
    if(enabled)deploy_stop();
    for(int i=0;i<count;i++){
        struct netif *iface=&ports[i].iface;
        // Do not send DHCPRELEASE during a hot restart.
        netif_set_down(iface);
        netif_remove(iface);
        release_port(&ports[i]);
    }
}
