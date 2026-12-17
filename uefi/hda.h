/* SPDX-License-Identifier: GPL-2.0-or-later
 * Intel High Definition Audio specification 1.0a, controller registers. */
#include "dual.h"
static char hda_info[10][32]={"No PCI HDA controller"};
static void hda_inspect(void);
const char *pc_audio_info(unsigned i){
#ifdef PIN_RAVEN_AUDIO
    if(!i)hda_inspect();
#endif
    return i<10&&hda_info[i][0]?hda_info[i]:"-";
}
static EFI_PCI_IO_PROTOCOL *hda;
static unsigned hread(unsigned offset,unsigned width){
    UINT32 val=0;
    if(EFI_ERROR(hda->Mem.Read(hda,width,0,offset,1,&val)))return ~0u;
    return val;
}
static void hda_probe(void){
    EFI_BOOT_SERVICES *bs=st->BootServices;
    EFI_GUID id=EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles=NULL;
    UINTN n=0;
    unsigned j=0;
    if(EFI_ERROR(bs->LocateHandleBuffer(ByProtocol,&id,NULL,&n,&handles)))return;
    for(UINTN i=0;i<n&&j<4;i++){
        EFI_PCI_IO_PROTOCOL *pci;
        UINT32 cfg[3];
        if(EFI_ERROR(bs->HandleProtocol(handles[i],&id,(void **)&pci))||
           EFI_ERROR(pci->Pci.Read(pci,EfiPciIoWidthUint32,0,3,cfg))||
           cfg[2]>>16!=0x0403)continue;
        snprintf(hda_info[j++],32,"HDA %04x:%04x PCI %04x",cfg[0]&65535,cfg[0]>>16,cfg[1]&65535);
        if(cfg[0]==0x15e31022)
            hda=pci;
    }
    bs->FreePool(handles);
}
static int hwrite(unsigned off,unsigned width,UINT32 v){
    return !EFI_ERROR(hda->Mem.Write(hda,width,0,off,1,&v));
}
static int hwait(unsigned offset,unsigned width,unsigned mask,unsigned want){
    for(int i=0;i<100;i++){
        unsigned v=hread(offset,width);
        if(v!=~0u&&(v&mask)==want)return 1;
        st->BootServices->Stall(10);
    }
    return 0;
}
static UINT64 original_attrs;
static UINT16 pci_cmd;
static int was_reset,hda_busy;
static void hda_release(void){
    if(was_reset){hwrite(8,2,0);delay_ms(1);}
    /* Keep EFI's attribute cache and the PCI command register in sync. */
    UINT64 drop=EFI_PCI_IO_ATTRIBUTE_BUS_MASTER|EFI_PCI_IO_ATTRIBUTE_MEMORY;
    if(drop&~original_attrs)
        hda->Attributes(hda,EfiPciIoAttributeOperationDisable,drop&~original_attrs,NULL);
    hda->Attributes(hda,EfiPciIoAttributeOperationSet,original_attrs,NULL);
    hda->Pci.Write(hda,EfiPciIoWidthUint16,4,1,&pci_cmd);
    hda_busy=0;
}
static int hda_claim(void){
    UINT32 bar=0;
    if(!hda||hda_busy||EFI_ERROR(hda->Pci.Read(hda,EfiPciIoWidthUint16,4,1,&pci_cmd))||
       EFI_ERROR(hda->Pci.Read(hda,EfiPciIoWidthUint32,0x10,1,&bar))||
       !(bar&~15u)||(bar&1)||EFI_ERROR(hda->Attributes(hda,EfiPciIoAttributeOperationGet,0,&original_attrs))||
       EFI_ERROR(hda->Attributes(hda,EfiPciIoAttributeOperationEnable,EFI_PCI_IO_ATTRIBUTE_MEMORY,NULL)))return 0;
    hda_busy=1;was_reset=0;
    unsigned gc=hread(0,1),g=hread(8,2);
    if(gc!=0x4401||g==~0u)goto fail;
    if(!(g&1)){
        was_reset=1;
        delay_ms(1);
        if(!hwrite(8,2,1)||!hwait(8,2,1,1))goto fail;
        delay_ms(3);
    }
    if(hread(0x20,2)||hread(0x70,2)&1)goto fail;
    if((hread(0x4c,0)&2)||(hread(0x5c,0)&2))goto fail;
    for(unsigned i=0;i<((gc>>12)+((gc>>8)&15)+((gc>>3)&31));i++)
        if(hread(0x80+32*i,0)&2)goto fail;
    return 1;
fail:
    snprintf(hda_info[4],32,"busy GCAP %x GCTL %x",gc,g);
    hda_release();return 0;
}
static unsigned verb(unsigned node,unsigned cmd){
    if(!hwait(0x68,1,1,0)||!hwrite(0x68,1,2)||!hwrite(0x60,2,(node<<20)|cmd)||
       !hwrite(0x68,1,1)||!hwait(0x68,1,3,2))return ~0u;
    return hread(0x64,2);
}
static void hda_inspect(void){
    if(!hda_claim())return;
    snprintf(hda_info[4],32,"GCAP %04x GCTL %x SD %x",hread(0,1),hread(8,2),hread(14,1));
    unsigned codec=verb(0,0xf0000),nodes=verb(1,0xf0004);
    snprintf(hda_info[5],32,"codec %08x nodes %x",codec,nodes);
    hda_release();
}
/* Raven 15e3 + 14f1:1f87. Codec zero, DAC 10 -> headphone pin 16.
 * Eight 4 KiB descriptors plus a dedicated BDL page. Use only the DMA
 * address supplied by the PCI I/O common-buffer mapping. */
#define HDA_SD 0x100u
#define HDA_FRAMES 8192u
static void *hbuf,*mapping;
static unsigned hp,submitted,consumed,queued,running,underruns,nonzero,last_tick;
static int route,configured,snoop_set;
static UINT8 old_snoop;
struct control {unsigned node,get,set,mask,value,old;};
static struct control hda_controls[]={
    {1,0xf0500,0x70500,15,0},
    {16,0xf0500,0x70500,15,0},
    {22,0xf0500,0x70500,15,0},
    {16,0xba000,0x3a000,255,0x80},
    {16,0xb8000,0x39000,255,0x80},
    {22,0xf0100,0x70100,255,0},
    {22,0xf0700,0x70700,255,0xc0},
    {22,0xf0c00,0x70c00,255,2},
    {16,0xa0000,0x20000,65535,0x11},
    {16,0xf0600,0x70600,255,0x10}
};
static int hda_close(void){
    if(!hda_busy)return 0;
    if(route>=5)verb(16,0x3b080);
    if(configured){
        hwrite(HDA_SD,0,0);
        if(!hwait(HDA_SD,0,2,0)){
            /* Never free memory while the controller could still fetch it. */
            hda->Attributes(hda,EfiPciIoAttributeOperationDisable,EFI_PCI_IO_ATTRIBUTE_BUS_MASTER,NULL);
            strcpy(hda_info[9],"DMA stop failed");
            return -1;
        }
        hwrite(HDA_SD+24,2,0);hwrite(HDA_SD+28,2,0);
        hwrite(HDA_SD+2,0,0);hwrite(HDA_SD+3,0,0x1c);
        configured=0;
    }
    while(route){
        struct control *c=&hda_controls[--route];
        verb(c->node,c->set|c->old);
    }
    if(hbuf&&!(pci_cmd&4))hda->Attributes(hda,EfiPciIoAttributeOperationDisable,EFI_PCI_IO_ATTRIBUTE_BUS_MASTER,NULL);
    if(snoop_set){
        hda->Pci.Write(hda,EfiPciIoWidthUint8,0x42,1,&old_snoop);
        snoop_set=0;
    }
    if(mapping){hda->Unmap(hda,mapping);mapping=NULL;}
    if(hbuf){hda->FreeBuffer(hda,9,hbuf);hbuf=NULL;}
    hda_release();
    running=0;
    return 0;
}
static int hda_supported(void){
    if(!hda_claim())return 0;
    int ok=hread(0,1)==0x4401&&verb(0,0xf0000)==0x14f11f87&&
        verb(22,0xf1c00)==0x03211040&&(verb(22,0xf0200)&255)==16&&
        verb(16,0xf0012)==0x80034a4a&&(verb(16,0xf000a)&0x20040)==0x20040;
    hda_release();
    return ok;
}
static int hda_open(uint32_t rate,uint32_t channels){
    if(rate!=48000||channels!=2||!hda_claim())return -1;
    EFI_PHYSICAL_ADDRESS dma=0;
    UINTN bytes=9*4096;
    const char *why="controller";
    if(hread(0,1)!=0x4401||verb(0,0xf0000)!=0x14f11f87)goto fail;
    /* Raven DMA snooping, same PCI field as Linux hda_intel.c. */
    why="snoop";
    if(EFI_ERROR(hda->Pci.Read(hda,EfiPciIoWidthUint8,0x42,1,&old_snoop)))goto fail;
    UINT8 snoop=(old_snoop&~7u)|2;
    if(EFI_ERROR(hda->Pci.Write(hda,EfiPciIoWidthUint8,0x42,1,&snoop)))goto fail;
    snoop_set=1;
    why="buffer allocation";
    if(EFI_ERROR(hda->AllocateBuffer(hda,AllocateAnyPages,EfiBootServicesData,9,&hbuf,0)))goto fail;
    memset(hbuf,0,bytes);
    why="DMA map";
    if(EFI_ERROR(hda->Map(hda,EfiPciIoOperationBusMasterCommonBuffer,hbuf,&bytes,&dma,&mapping))||
       bytes!=9*4096||(dma&127))goto fail;
    UINT64 *bdl=hbuf;
    for(unsigned i=0;i<8;i++){bdl[2*i]=dma+4096*(i+1);bdl[2*i+1]=4096;}
    __asm__ volatile("mfence":::"memory");
    why="bus master";
    UINT16 cmd=0;
    if(EFI_ERROR(hda->Attributes(hda,EfiPciIoAttributeOperationEnable,EFI_PCI_IO_ATTRIBUTE_BUS_MASTER,NULL)))goto fail;
    if(EFI_ERROR(hda->Pci.Read(hda,EfiPciIoWidthUint16,4,1,&cmd))||(cmd&6)!=6)goto fail;
    why="stream reset";
    configured=1;
    if(!hwrite(HDA_SD,0,1)||!hwait(HDA_SD,0,1,1))goto fail;
    delay_ms(1);
    if(!hwrite(HDA_SD,0,0)||!hwait(HDA_SD,0,1,0))goto fail;
    why="stream setup";
    delay_ms(1);
    if(!hwrite(HDA_SD+3,0,0x1c)||!hwrite(HDA_SD+2,0,0x10)||
       !hwrite(HDA_SD+8,2,32768)||!hwrite(HDA_SD+12,1,7)||!hwrite(HDA_SD+18,1,0x11)||
       !hwrite(HDA_SD+28,2,dma>>32)||!hwrite(HDA_SD+24,2,(UINT32)dma))goto fail;
    why="codec route";
    while((unsigned)route<sizeof hda_controls/sizeof *hda_controls){
        struct control *c=&hda_controls[route];
        unsigned old=verb(c->node,c->get);
        if(old==~0u)goto fail;
        c->old=old&c->mask;
        route++;
        if(verb(c->node,c->set|c->value)==~0u)goto fail;
        if(route<=3)delay_ms(2);
    }
    why="codec readback";
    if(verb(16,0xf0600)!=0x10||verb(16,0xa0000)!=0x11||
       verb(16,0x3b03e)==~0u||(verb(16,0xba000)&255)!=0x3e)goto fail;
    submitted=consumed=hp=queued=running=underruns=nonzero=0;
    snprintf(hda_info[2],32,"snoop %x to %x",old_snoop,snoop);
    strcpy(hda_info[6],"Headphones 48k stereo S16");
    strcpy(hda_info[9],"priming");
    return 48000;
fail:
    snprintf(hda_info[6],32,"failed %s %d",why,route);
    hda_close();return -1;
}
static int hda_write(const void *src,uint32_t n){
    if(!configured||!src)return -1;
    unsigned *ring=(unsigned*)hbuf+1024;
    if(running){
        unsigned pos=hread(HDA_SD+4,2),status=hread(HDA_SD+3,0);
        if(pos>=32768||(status&0x18)){
            snprintf(hda_info[9],32,"DMA fault %x pos %x",status,pos);
            return -1;
        }
        unsigned delta=(pos/4-hp)&(HDA_FRAMES-1);
        if(delta)last_tick=ticks();
        else if(ticks()-last_tick>2400000){snprintf(hda_info[9],32,"stall %x %x %x",hread(HDA_SD,2),hread(HDA_SD+24,2),hread(HDA_SD+12,1));
            UINT32 pci=0;hda->Pci.Read(hda,EfiPciIoWidthUint32,4,1,&pci);snprintf(hda_info[2],32,"pci %x snoop %x",pci,old_snoop);
            snprintf(hda_info[3],32,"fifo %x hi %x dat %x",hread(HDA_SD+16,1),hread(HDA_SD+28,2),hread(0x24,2));return -1;}
        for(unsigned i=0;i<delta;i++)ring[(hp+i)&(HDA_FRAMES-1)]=0;
        hp=pos/4;consumed+=delta;
        if(delta>queued){queued=256;underruns++;}
        else queued-=delta;
    }
    if(n>4096-queued)n=4096-queued;
    for(unsigned i=0;i<n;i++){
        unsigned pair;
        memcpy(&pair,(const unsigned char*)src+4*i,4);
        nonzero+=pair!=0;
        ring[(hp+queued+i)&(HDA_FRAMES-1)]=pair;
    }
    queued+=n;submitted+=n;
    __asm__ volatile("sfence":::"memory");
    if(!running&&queued>=1536){
        if(!hwrite(HDA_SD,0,2)||!hwait(HDA_SD,0,2,2))return -1;
        running=1;last_tick=ticks();
    }
    snprintf(hda_info[7],32,"accepted %u",submitted);
    snprintf(hda_info[8],32,"DMA %u signal %u",consumed,nonzero);
    snprintf(hda_info[9],32,"queue %u gaps %u",queued,underruns);
    return n;
}
void pc_cart_audio(struct cart_engine2 *e){
    e->pgl.surface.base.v1.features&=~CART_AUDIO;
    e->audio_open=NULL;e->audio_write=NULL;e->audio_close=NULL;
#ifdef PIN_RAVEN_AUDIO
    if(hda_supported()){
        e->pgl.surface.base.v1.features|=CART_AUDIO;
        e->audio_open=hda_open;e->audio_write=hda_write;e->audio_close=hda_close;
    }
#else
    strcpy(hda_info[6],"Raven audio trial disabled");
#endif
}
