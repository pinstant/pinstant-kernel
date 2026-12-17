// SPDX-License-Identifier: MIT
// SameBoy and its boot programs are provided by SDK ports/gameboy.
#include "pocket.h"
#include "gb.h"
#include "bootroms.h"

static uint32_t pixels[160*144];
static void boot_callback(GB_gameboy_t *g,GB_boot_rom_t type){
    if(type>=GB_BOOT_ROM_CGB_0)GB_load_boot_rom_from_buffer(g,cgb_boot,sizeof cgb_boot);
    else GB_load_boot_rom_from_buffer(g,dmg_boot,sizeof dmg_boot);
}
static uint32_t encode(GB_gameboy_t *g,uint8_t r,uint8_t green,uint8_t b){
    return (r<<16)|(green<<8)|b;
}
static void render(int paused){
    clearScreen(BG);
    for(unsigned y=0;y<144;y++){
        unsigned *dst=(unsigned*)fb+(24+y*3)*640+80;
        for(unsigned x=0;x<160;x++){
            unsigned c=pixels[160*y+x];
            for(unsigned j=0;j<3;j++,dst++) dst[0]=dst[640]=dst[1280]=c;
        }
    }
    if(paused)drawStringAA("Pause",8,230,PINK,2);
    flip();
}

int gb_play(int index,unsigned limit){
    unsigned len=0;
    const unsigned char *rom=library_open(index,&len);
    if(!rom||len<0x8000||len>(8u<<20)||len%16384){library_close();return 0;}
    GB_gameboy_t *g=GB_alloc();
    if(!g){library_close();return 0;}
    GB_init(g,(rom[0x143]&128)?GB_MODEL_CGB_E:GB_MODEL_DMG_B);
    GB_set_boot_rom_load_callback(g,boot_callback);
    GB_set_pixels_output(g,pixels);
    GB_set_rgb_encode_callback(g,encode);
    GB_set_border_mode(g,GB_BORDER_NEVER);
    GB_load_rom_from_buffer(g,rom,len);
    library_close();
    GB_reset(g);
    unsigned keys[]={RIGHT,LEFT,UP,DOWN,KEY_A,KEY_B,SELECT,START};
    int varied=0;unsigned prev=0,paused=0,frames=0;
    if(!limit)release(KEY_A|START);
    while(!limit||frames<limit){
        unsigned t=ticks(),k=limit?(frames==300?START:0):buttons();
        if((k&FN)||(k&(L1|R1))==(L1|R1))break;
        if((k&~prev)&X)paused^=1;
        prev=k;
        for(int i=0;i<8;i++)GB_set_key_state(g,i,!!(k&keys[i]));
        if(!paused)GB_run_frame(g);
        render(paused);
        if(limit&&frames>=240&&frames%10==9)for(unsigned i=1;i<160*144;i++)if(pixels[i]!=pixels[0]){varied=1;break;}
        frames++;
        if(!limit)while(ticks()-t<401817u);
    }
    GB_dealloc(g);
    if(!limit)release(FN|L1|R1);
    return !limit||varied;
}
