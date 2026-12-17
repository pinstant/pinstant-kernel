#include "ui.h"
#include "board.h"
#include "games.h"
#include "storage.h"
#include "profile.h"
#include <string.h>
#include <stdio.h>
extern void input_frame(unsigned frame),plat_print(const char *),plat_error(const char *);
extern unsigned held_buttons(void);
extern double plat_time(void);
extern void start_quake(void);
extern void ps101_wifi_setup(void),ps101_wifi_sync(void);
static int in_ram;
const char *ps101_renderer(void){return "PGL Pocket ARM32";}
static const char game_id[]="com.idsoftware.quake";
int storage_system_card(void){return 0;}
uint32_t storage_generation(void){return 1;}
void storage_info(storage_info_t *s){
    memset(s,0,sizeof *s);
    s->state=CARD_READY;
    s->read_only=1;
    s->fs=in_ram?CARD_FS_NONE:CARD_FS_FAT32;
    strcpy(s->label,in_ram?"PS101 RAM":"PS101 SD");
}
#ifdef PIN_DASH_CARTS
#include "../../cart/ui_scale.h"
uint32_t games_generation(void){return shelf_generation();}
int games_count(void){return 1+shelf_count();}
#else
uint32_t games_generation(void){return 1;}
int games_count(void){return 1;}
#endif
int games_get(int i,game_info_t *g){
#ifdef PIN_DASH_CARTS
    if(i){
        const struct cart_meta *m=shelf_get(i-1);
        if(!m)return -1;
        memset(g,0,sizeof *g);
        CART_INFO(g,m);
        return 0;
    }
#endif
    if(i)return -1;
    memset(g,0,sizeof *g);
    strcpy(g->id,game_id);
    strcpy(g->title,"Quake");
    strcpy(g->creator_name,"id Software");
    strcpy(g->category,"Shooter");
    strcpy(g->version_name,"Shareware 1.06");
    strcpy(g->description,"Episode 1   /   The Slipgate Complex\nPinstant PS101   /   PGL");
    g->size_bytes=PS101_PAK_BYTES;
    g->version=106;g->playable=1;
    return 0;
}
int games_launch(const char *id){
#ifdef PIN_DASH_CARTS
    if(strcmp(id,game_id))return shelf_play(shelf_find(id));
#endif
    if(strcmp(id,game_id))return -1;
    start_quake();
    return 0;
}
void dashboard(int emu,int ram){
    in_ram=ram;
#ifdef PIN_DASH_CARTS
    if(!emu){
        shelf_init();
        if(!ram){ui_scale_load=dash_scale_read;ui_scale_save=dash_scale_write;}
    }
#endif
    plat_print("DASH INIT\n");
    if(ui_init(1920,1080))plat_error("ERROR UI INIT");
    if(!emu)ps101_wifi_setup();
    unsigned last_mask=0;
    ui_input_t in={.pad_last=1};
    const unsigned keys[]={UIK_UP,UIK_DOWN,UIK_LEFT,UIK_RIGHT,UIK_OK,UIK_BACK,UIK_OK,UIK_TAB,
        UIK_TAB_PREV,UIK_TAB_NEXT,UIK_INFO};
    unsigned tick=0;
    for(;;){
        feed();
        input_frame(0);
#ifdef PIN_DASH_CARTS
        extern void dashboard_update_poll(void);
        dashboard_update_poll();
        shelf_poll();
#endif
        unsigned mask=held_buttons();
        if(!emu&&!ui_wifi_active()&&(mask&~last_mask&(1u<<20)))ui_wifi_open();
        last_mask=mask;
        in.held=0;
        for(unsigned i=0;i<sizeof keys/sizeof *keys;i++)if(mask&(1u<<i))in.held|=keys[i];
        if(ui_wifi_active()&&(mask&64))in.held=(in.held&~UIK_OK)|UIK_ALT;
        if(emu && REG(0x87f00000)!=0x51494e50u && tick==3)in.held=UIK_OK;
        ui_frame(emu?tick*100:(long)(plat_time()*1000),&in);
        if(!emu)ps101_wifi_sync();
        if(tick<5){
            ui_test_info_t state;
            ui_test_info(&state);
            char line[56];
            snprintf(line,sizeof line,"DASH focus=%d items=%d dialog=%d\n",state.focus,state.nitems,state.dlg);
            plat_print(line);
        }
        tick++;
    }
}
