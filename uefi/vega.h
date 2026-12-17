/* SPDX-License-Identifier: GPL-2.0-or-later
 * PCI 1002:15d8 rev c2. Firmware owns the device. Only read fixed status
 * registers via the bounded EFI PCI I/O protocol. No indexed access.
 * Register sources: AMD SOC15 vega10_ip_offset, gc_9_1, sdma0_4_1,
 * pwr_10_0 and nbio_7_0 offset headers and SMU10 smu10_is_gfx_on. */
static char vega_state[4][32]={"Vega probe unavailable","-","-","-"};
static unsigned vega_index;
static int vega_reg(EFI_PCI_IO_PROTOCOL *pci,unsigned word,UINT32 *value){
    EFI_STATUS rc=pci->Mem.Read(pci,EfiPciIoWidthUint32,vega_index,4*word,1,value);
    if(!EFI_ERROR(rc)&&*value!=0xffffffffu)return 1;
    snprintf(vega_state[0],32,"BAR5 %x %s %u",word,EFI_ERROR(rc)?"error":"all ones",(unsigned)rc);
    return 0;
}
static void vega_probe(EFI_PCI_IO_PROTOCOL *pci){
    UINT32 power,mb,me,mec,ctrl,base,hi,sdma,rb,status,addr;
    UINT32 bar=0;
    if(EFI_ERROR(pci->Pci.Read(pci,EfiPciIoWidthUint32,0x24,1,&bar))||!bar||(bar&15))return;
    for(vega_index=0;vega_index<6;vega_index++){
        void *desc=NULL;
        EFI_STATUS rc=pci->GetBarAttributes(pci,vega_index,NULL,&desc);
        if(EFI_ERROR(rc)||!desc)continue;
        UINT64 size=0,base=0;
        unsigned char *p=desc;
        if(p[0]==0x8a&&p[1]>=43&&!p[3]){
            memcpy(&base,p+14,8);
            memcpy(&size,p+38,8);
        }
        if(vega_index==5)snprintf(vega_state[1],32,"desc %x %u %u KiB %u",p[0],p[1],p[3],(unsigned)(size>>10));
        st->BootServices->FreePool(desc);
        if(base==bar&&size>=0x60000&&size<=0x100000){
            snprintf(vega_state[1],32,"index %u KiB %u",vega_index,(unsigned)(size>>10));
            break;
        }
    }
    if(vega_index==6)return;
    if(vega_reg(pci,0xd20+0xc3,&mb))
        snprintf(vega_state[2],32,"UMA %u MiB",mb);
    else mb=0;
    if(!vega_reg(pci,0x16a00+0x183,&power))return;
    unsigned off=(power>>1)&3;
    snprintf(vega_state[0],32,"UMA %u MiB gfxoff %u",mb,off);
    if(off!=2)return;
    if(vega_reg(pci,0x2000+4,&status)&&vega_reg(pci,0x2000+0x63e,&addr))
        snprintf(vega_state[1],32,"GRBM %08x GB %08x",status,addr);
    if(vega_reg(pci,0x2000+0x1b6,&me)&&vega_reg(pci,0x2000+0x8d,&mec)&&
       vega_reg(pci,0x2000+0x1041,&ctrl)&&vega_reg(pci,0x2000+0x1040,&base)&&
       vega_reg(pci,0x2000+0x10b1,&hi))
        snprintf(vega_state[2],32,"halt CP %x MEC %x RB0 %s",
                 (me>>24)&0x15,(mec>>28)&5,((base||hi)&&(ctrl&63))?"set":"unset");
    if(vega_reg(pci,0x1260+0x2a,&sdma)&&vega_reg(pci,0x1260+0x80,&rb))
        snprintf(vega_state[3],32,"SDMA0 halt %u ring %u",sdma&1,rb&1);
}
