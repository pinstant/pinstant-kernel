/* SPDX-License-Identifier: GPL-2.0-or-later
 * Minimal PC64 RAM application. Reuse the existing GOP and LAN code. */
#include "../uefi/firmware.c"
#include "library.h"
static void publish_code(uint8_t *p,unsigned n){__asm__ volatile("mfence":::"memory");}

static struct pc_boot *handoff;
static unsigned last_tick;
uint64_t pin_time_us(void){return (cycles()-epoch)*1000/cycles_per_ms;}
int open_library(EFI_HANDLE image,EFI_BOOT_SERVICES *bs){
    EFI_GUID id=EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_LOADED_IMAGE *info;
    if(!EFI_ERROR(bs->HandleProtocol(image,&id,(void**)&info)) &&
       info->LoadOptions && info->LoadOptionsSize==sizeof(struct pc_boot))
        handoff=info->LoadOptions;
    return 0;
}
void close_library(void){}
int library_scan(void){return 0;}
static uint32_t device_input(void){
    if(quit)return 32;
    unsigned k=buttons();
    return (k&LEFT?4:0)|(k&RIGHT?8:0)|(k&KEY_A?16:0)|
           (k&(START|KEY_B|EXIT_TO_EFI)?32:0);
}
static void device_present(void){
    pc_present(pixels[0],320,240);
    if(screen_error){quit=1;return;}
    do{
        if(lan_poll(1)){quit=1;break;}
        delay_ms(1);
    }while(ticks()-last_tick<800000);
    last_tick=ticks();
}
void menu(void){
    if(!handoff || handoff->magic!=PC_BOOT_MAGIC)return;
    if(handoff->trial)handoff->revert=1;
    EFI_PHYSICAL_ADDRESS code=0;
    UINTN pages=(SLOT_BYTES*SLOT_COUNT+4095)/4096;
    if(EFI_ERROR(st->BootServices->AllocatePages(AllocateAnyPages,EfiLoaderCode,pages,&code))){
        screen_error=1;return;
    }
    library_base=(uint8_t*)(uintptr_t)code;
    library_loop();
    st->BootServices->FreePages(code,pages);
}
