#include "pocket.h"
#include "nes.h"
static Nes unit;
static int open_game(int index){
    unsigned n=0;const void *data=library_open(index,&n);
    int ok=data&&nes_open(&unit,data,n);
    library_close();return ok;
}
static int step(unsigned k){
    JoypadInput *j=&unit.input.port[0].joyp;
    j->A=!!(k&KEY_A);j->B=!!(k&KEY_B);j->start=!!(k&START);j->select=!!(k&SELECT);
    j->left=!!(k&LEFT);j->right=!!(k&RIGHT);j->up=!!(k&UP);j->down=!!(k&DOWN);
    return nes_run(&unit,emulator_get_ticks(unit.core)+unit.core->master_ticks_per_frame,NULL,NULL);
}
static void show(void){
    // Integer 2x, 64-pixel side borders. Draw directly into the spare surface.
    for(unsigned y=0;y<240;y++){
        unsigned *a=(unsigned*)fb+y*1280+64,*b=a+640;
        for(unsigned x=0;x<256;x++){
            unsigned c=unit.pixels[y*256+x];
            *a++=c;*a++=c;*b++=c;*b++=c;
        }
    }
    flip();
}
int nes_test(void){
    if(!open_game(0))return 0;
    unsigned begin=ticks(),ok=1,logic=0;
    for(int i=0;i<60;i++){
        unsigned t=ticks();
        if(!step(i>10&&i<35?LEFT:0)){ok=0;break;}
        logic+=ticks()-t;
        if(i==0||i==1)clearScreen(BG);
        show();
    }
    REPORT[50]=logic;REPORT[45]=ticks()-begin;REPORT[46]=unit.frames;
    REPORT[47]=nes_hash(unit.pixels,sizeof unit.pixels);
    size_t size=0;void *state=nes_state(&unit,&size);
    ok=ok&&state&&step(RIGHT);
    unsigned hash=nes_hash(unit.pixels,sizeof unit.pixels);
    ok=ok&&nes_restore(&unit,state,size)&&step(RIGHT)&&hash==nes_hash(unit.pixels,sizeof unit.pixels);
    free(state);nes_close(&unit);
    REPORT[48]=ok;
    return ok;
}
void play(int index){
    const char *format=library_format(index);
    if(strcmp(format,"nes")){
        int ok;
        if(!strcmp(format,"md")||!strcmp(format,"sfc"))ok=cartridge_play(index,0);
        else if(!strcmp(format,"a26"))ok=atari_play(index,0);
        else ok=gb_play(index,0);
        if(!ok){
            clearScreen(BG);center("Cartridge unavailable",175,INK,4);
            center("Check the file and engine",250,MUTED,3);flip();delay_ms(1200);
        }
        return;
    }
    if(!open_game(index)){
        clearScreen(BG);center("Cartridge unavailable",175,INK,4);
        center("Check the iNES format and mapper",250,MUTED,3);flip();delay_ms(1400);return;
    }
    release(KEY_A|START);
    size_t length=0;void *slot=NULL;
    unsigned prev=0,notice=0,started=ticks(),frames=0;int paused=0;
    const char *msg="";
    for(;;){
        unsigned t=ticks(),k=buttons(),press=k&~prev;prev=k;
        if((k&FN)||(k&(L1|R1))==(L1|R1))break;
        if(press&X)paused^=1;
        if(press&L2){
            void *sav=nes_state(&unit,&length);
            if(sav){free(slot);slot=sav;msg="Saved";notice=55;}
        }
        if(press&R2){
            msg=slot&&nes_restore(&unit,slot,length)?"Loaded":"Empty";notice=55;
        }
        if(!paused&&!step(k))break;
        fillRect(0,0,64,480,BG);fillRect(576,0,64,480,BG);
        if(paused||notice)drawStringAA(paused?"Pause":msg,6,230,PINK,2);
        if(notice)notice--;
        show();
        frames++;
        unsigned target=399344u;
        while(ticks()-t<target);
        if(ticks()-started>24000000){REPORT[49]=frames;started=ticks();frames=0;}
    }
    free(slot);nes_close(&unit);release(FN|L1|R1);
}
#ifdef BENCH
void nes_catalog_test(void){
    for(int i=1;i<REPORT[42]&&REPORT[108]<8;i++){
        if(strcmp(library_format(i),"nes"))continue;
        unsigned slot=REPORT[108]++;
        if(!open_game(i))continue;
        int varied=0;
        for(int j=0;j<200;j++){
            if(!step(j==140?START:0)){varied=0;break;}
            if(j>140&&j%10==9)for(int n=1;n<256*240;n++)if(unit.pixels[n]!=unit.pixels[0]){varied=1;break;}
            show();
        }
        if(varied)REPORT[109]|=1u<<slot;
        nes_close(&unit);
    }
}
#endif
