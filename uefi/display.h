/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "scanout.h"
#include "vega.h"
static char adapter[32]="PCI display unavailable";
static struct pc_scanout scan;
static struct pc_damage damage;
static char brand[49];
static unsigned average_us,area;
static unsigned direct, samples, blit_us, stream_us;
static void display_probe(void){
    unsigned a,b,c,d;
    __asm__ volatile("cpuid":"=a"(a),"=b"(b),"=c"(c),"=d"(d):"a"(0x80000000u));
    if(a>=0x80000004u)for(unsigned i=0;i<3;i++){
        unsigned words[4];
        __asm__ volatile("cpuid":"=a"(words[0]),"=b"(words[1]),"=c"(words[2]),"=d"(words[3]):"a"(0x80000002u+i));
        memcpy(brand+16*i,words,16);
    }
    EFI_BOOT_SERVICES *bs=st->BootServices;
    EFI_GUID id=EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles=NULL;
    UINTN n=0;
    if(EFI_ERROR(bs->LocateHandleBuffer(ByProtocol,&id,NULL,&n,&handles)))return;
    for(UINTN i=0;i<n;i++){
        EFI_PCI_IO_PROTOCOL *pci;
        UINT32 cfg[3];
        if(EFI_ERROR(bs->HandleProtocol(handles[i],&id,(void **)&pci))||
           EFI_ERROR(pci->Pci.Read(pci,EfiPciIoWidthUint32,0,3,cfg))||
           cfg[2]>>24!=3)continue;
        unsigned vendor=cfg[0]&65535;
        snprintf(adapter,sizeof adapter,"PCI %04x:%04x rev %02x",vendor,cfg[0]>>16,cfg[2]&255);
        if(cfg[0]==0x15d81002u&&(cfg[2]&255)==0xc2){
            if(cfg[1]&2)vega_probe(pci);
            else snprintf(vega_state[0],32,"PCI memory disabled %04x",cfg[1]&65535);
        }
        if(vendor==0x1002)break;
    }
    bs->FreePool(handles);
}
static void display_reset(unsigned sw,unsigned sh){
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m=gop->Mode->Info;
    direct=samples=blit_us=stream_us=0;
    damage.valid=average_us=area=0;
    if(sw==320&&sh==240&&m->PixelFormat==PixelBlueGreenRedReserved8BitPerColor)
        direct=scanout_setup(&scan,gop->Mode->FrameBufferBase,gop->Mode->FrameBufferSize,
            m->PixelsPerScanLine,m->HorizontalResolution,m->VerticalResolution,
            left,top,out_w,out_h);
}
/* Compare eight complete frames per path, skipping the first cold frame.
 * Prefer dirty spans for sparse updates, even on a slow aperture. */
static int use_scanout(void){
    return direct && (samples<17 ? (samples&1) : (area<out_w*180||stream_us<blit_us));
}
static void display_measure(uint64_t start,int streamed){
    unsigned us=(unsigned)((cycles()-start)*1000/cycles_per_ms);
    if(samples>=17){average_us=(average_us*7+us+4)/8;return;}
    if(samples){
        if(streamed)stream_us+=us;
        else blit_us+=us;
    }
    samples++;
}
const char *pc_display_info(unsigned which){
    static char buf[32];
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m=gop->Mode->Info;
    if(!which)return adapter;
    if(which>=6&&which<10)return vega_state[which-6];
    if(which==3||which==4){
        memcpy(buf,brand+(which-3)*24,24);
        buf[24]=0;
        return buf;
    }
    if(which==5){
        if(source_w!=320||source_h!=240||samples<17)return "-";
        snprintf(buf,sizeof buf,"present avg %u us",average_us);
        return buf;
    }
    if(which==1)snprintf(buf,sizeof buf,"%ux%u pitch %u fmt %u",m->HorizontalResolution,
        m->VerticalResolution,m->PixelsPerScanLine,(unsigned)m->PixelFormat);
    else if(source_w!=320||source_h!=240) return "Launch a cart for timings";
    else if(samples<17)return "Sampling display";
    else if(!direct)snprintf(buf,sizeof buf,"GOP %u us",blit_us/16);
    else snprintf(buf,sizeof buf,"full GOP %u FB %u us",blit_us/8,stream_us/8);
    return buf;
}
