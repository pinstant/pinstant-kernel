#include <pinstant/pin_abi.h>
#include <pinstant/pin_shell.h>
#include "ui.h"
#include "pocket.h"
#ifdef PIN_PROFILE_UEFI
#include "../../uefi/network.h"
#endif

static int count,extra;
int snake(void);
struct pin_image snake_art(int k);
int pin_shell_apps_loading(void){return 0;}
#ifdef PIN_DASH_CARTS
#include "../../cart/ui_scale.h"
uint32_t pin_shell_apps_generation(void){extra=module_scan();return shelf_generation();}
#else
uint32_t pin_shell_apps_generation(void){return 1;}
#endif
int pin_shell_app_count(void){return count+2+extra;}
uint32_t pin_shell_card_generation(void){return 1;}
void pin_shell_card_info(struct pin_shell_card_info *out){
    memset(out,0,sizeof *out);
    if(REPORT[35]==2){
        out->state=PIN_CARD_READY;out->fs=PIN_FS_FAT32;
        out->read_only=1;out->size_bytes=(uint64_t)REPORT[51]*512;
        out->free_bytes=(uint64_t)REPORT[80]*512;strcpy(out->label,"HOME");
    }
}
// Cartridge filenames use extensions. Dashboard and Store records use
// format IDs, including "atari2600" for files under roms/a26.
static const struct builtin_system {
    const char *extension,*format,*label,*name,*engine,*id;
} systems[]={
    {"nes","nes","NES","Nintendo Entertainment System","Pinstant NES","pocket.nes"},
#ifdef PIN_PROFILE_UEFI
    {"gb","gb","Game Boy","Game Boy","SameBoy","pocket.sameboy"},
    {"gbc","gbc","Game Boy Color","Game Boy Color","SameBoy","pocket.sameboy"},
    {"a26","atari2600","Atari 2600","Atari 2600","z26","pocket.z26"},
#endif
};
int pin_shell_system_count(void){return sizeof systems/sizeof *systems;}
int pin_shell_system_get(int i,struct pin_system_info *o){
    if(i<0||i>=pin_shell_system_count())return -1;
    const struct builtin_system *s=&systems[i];
    memset(o,0,sizeof *o);
    strcpy(o->format,s->format);strcpy(o->short_name,s->label);
    strcpy(o->name,s->name);strcpy(o->engine_name,s->engine);
    for(int j=0;j<count;j++)o->n_games+=!strcmp(library_format(j),s->extension);
    return 0;
}
int pin_shell_app_get(int i,struct pin_app_info *a){
    if(i<0||i>=pin_shell_app_count())return -1;
    memset(a,0,sizeof *a);
    snprintf(a->id,sizeof a->id,"pocket.%d",i);
    a->playable=a->version=a->sdk_api=1;
    if(i>count+1)return module_info(i-count-2,a);
    if(i==count+1){
        strcpy(a->type,"game");strcpy(a->title,"Snake");strcpy(a->id,"org.pinstant.snake");
#ifdef PIN_DASH_CARTS
        if(shelf_find("org.pinstant.snake")>=0){
            strcpy(a->id,"pocket.snake");
            strcpy(a->title,"Snake (built-in)");
        }
#endif
        strcpy(a->version_name,"1.0.1");a->version=2;
        strcpy(a->creator_name,"Pinstant");strcpy(a->category,"Arcade");
#ifdef PIN_PROFILE_UEFI
        strcpy(a->description,"Enter starts a game. Use the arrows or WASD to steer. Esc pauses and F1 returns to the dashboard. Best scores last until you exit.");
#else
        strcpy(a->description,"Collect fruit, chase bonus stars and avoid the walls and your tail. A starts the game, D-pad steers and Start pauses. L1 + R1 returns to the dashboard. Your best score stays in RAM until reboot.");
#endif
        return 0;
    }
    if(i==count){
        strcpy(a->type,"app");
#ifdef PIN_PROFILE_UEFI
        strcpy(a->title,"System check");
        strcpy(a->description,"Check the keyboard, display and boot volume.");return 0;
#else
        strcpy(a->title,"R40 Controls");
        strcpy(a->description,"Check the handheld buttons and SD card.");return 0;
#endif
    }
    strcpy(a->type,"game");
    strcpy(a->format,library_format(i));
    strcpy(a->format_name,library_label(i));
    for(int j=0;j<pin_shell_system_count();j++){
        if(strcmp(library_format(i),systems[j].extension))continue;
        strcpy(a->format,systems[j].format);
        strcpy(a->engine_name,systems[j].engine);
        break;
    }
#ifndef PIN_PROFILE_UEFI
    if(!a->engine_name[0])
        strcpy(a->engine_name,!strcmp(a->format,"sfc")?"LakeSnes":!strcmp(a->format,"md")?"ClownMDEmu":
               !strcmp(a->format,"a26")?"z26":"SameBoy");
#endif
    const char *name=library_name(i);
#ifdef PIN_PROFILE_UEFI
    // Store IDs make stable filenames, but the title belongs on the card.
    const char *title=library_title(i);
    if(title)name=title;
#endif
    snprintf(a->title,sizeof a->title,"%s",name);
    char *dot=strrchr(a->title,'.');if(dot)*dot=0;
    strcpy(a->category,"Arcade");
    if(i){
        if(!strcmp(library_format(i),"sfc"))
            strcpy(a->description,"Use A, B, X, Y, L1, R1, Start and Select. L1 + R1 returns to the dashboard.");
        else if(!strcmp(library_format(i),"md"))
            strcpy(a->description,"X, A and B map to Mega Drive A, B and C. Use Start to begin. L1 + R1 returns to the dashboard.");
        else if(!strcmp(library_format(i),"a26"))
            strcpy(a->description,"A fires, Start resets and Select changes game mode. X pauses. L1 + R1 returns to the dashboard.");
        else if(!strcmp(library_format(i),"nes"))
            strcpy(a->description,"A and B are the action buttons. X pauses, L2 saves and R2 restores. L1 + R1 returns to the dashboard.");
        else
            strcpy(a->description,"Use the D-pad, A, B, Start and Select. X pauses. L1 + R1 returns to the dashboard. Saves last only for this session.");
    }
    if(!i){
        a->size_bytes=24592;
#ifdef PIN_PROFILE_UEFI
        strcpy(a->creator_name,"Pinstant");
#else
        strcpy(a->creator_name,"Pinstant Pocket");
#endif
        strcpy(a->description,"Chase the gold stars and dodge the rocks. Steer with the D-pad and hold A to boost. X pauses, L2 saves and R2 restores for this session. Press L1 + R1 to return.");
    }
#ifdef PIN_PROFILE_UEFI
    strcpy(a->description,i ? "Arrow keys move. Enter and Backspace are A and B. Esc is Start. X pauses. F1 returns to the dashboard." :
        "Catch stars and dodge rocks. Use Left and Right to steer and Enter to boost. X pauses. F5 saves and F8 loads until you exit. F1 returns to the dashboard.");
#endif
    return 0;
}
void release(unsigned mask){
    unsigned k;
    while(((k=buttons())&mask)!=0){
#ifdef PIN_PROFILE_UEFI
        if(k&EXIT_TO_EFI)return;
#endif
        delay_ms(5);
    }
    delay_ms(20);
}
#ifdef PIN_PROFILE_UEFI
extern void controls(void);
#else
static void controls(void){
    const char *labels[]={"Up","Down","Left","Right","A","B","X","Y","L1","R1","L2","R2","Start","Select","Fn"};
    unsigned keys[]={UP,DOWN,LEFT,RIGHT,KEY_A,KEY_B,X,Y,L1,R1,L2,R2,START,SELECT,FN};
    unsigned seen=0;
    release(~0u);
    for(;;){
        unsigned k=buttons();seen|=k;
        if((k&(L1|R1))==(L1|R1))break;
        clearScreen(BG);logo_lockup_small(28,20,1000);
        label(461,29,"R40 controls",INK,1);
        for(int i=0;i<15;i++){
            int x=24+i%5*120,y=114+i/5*75;
            fillRect(x,y,110,63,k&keys[i]?PINK:PANEL);
            label(x+55,y+15,labels[i],k&keys[i]?BG:seen&keys[i]?PINK:MUTED,1);
        }
        label(320,356,REPORT[35]==2?"HOME mounted read-only":"Internal cartridge only",INK,0);
        label(320,407,"L1 + R1   Back",PINK,1);flip();delay_ms(20);
    }
    release(L1|R1);
}
#endif
int pin_shell_launch(const char *id){
    struct pin_app_info a;
    for(int i=0;i<pin_shell_app_count();i++){
        pin_shell_app_get(i,&a);
        if(!strcmp(id,a.id)){
            REPORT[57]++;
#ifdef PIN_PROFILE_UEFI
            if(i==count){controls();return 0;}
            extern int pc_playing;
            pc_playing=1;
            int rc=0;
            if(i>count+1)rc=module_launch(i-count-2);
            else if(i==count+1)rc=snake();
            else play(i);
            pc_playing=0;
            return rc;
#else
            if(i>count+1)return module_launch(i-count-2);
            if(i==count+1)return snake();
            if(i==count)controls();
#ifdef BENCH
            else REPORT[44]=nes_test();
#else
            else play(i);
#endif
            return 0;
#endif
        }
    }
    return -1;
}
uint64_t pin_time_us(void){
    static unsigned prev;static uint64_t elapsed;
    unsigned now=ticks();elapsed+=(unsigned)(now-prev);prev=now;
    return elapsed/24;
}
static unsigned input(unsigned k){
    unsigned keys[]={UP,DOWN,LEFT,RIGHT,KEY_A,KEY_B,START,L1,R1,L2,R2,Y,X},v=0;
    for(int i=0;i<13;i++)if(k&keys[i])v|=1u<<i;
#ifdef PIN_PROFILE_UEFI
    v &= ~UIK_TAB;
    if(k & START)v |= UIK_BACK;
    if(k & SELECT)v |= UIK_TAB;
#endif
    return v;
}
void menu(void){
    extra=module_scan();
    count=REPORT[42]?REPORT[42]:1;
    unsigned t=ticks();
    ui_clock_us=pin_time_us;
#ifdef PIN_PROFILE_UEFI
#ifdef PIN_DASH_CARTS
    ui_scale_load=dash_scale_read;
    ui_scale_save=dash_scale_write;
#endif
    if(ui_init(1920,1080))return;
#else
    if(ui_init(800,600))return;
#endif
    REPORT[52]=ticks()-t;
    ui_input_t in={.pad_style=UI_PAD_XBOX};
#ifndef PIN_PROFILE_UEFI
    in.pad_last=1;
#endif
    for(int i=0;i<2;i++){
        t=ticks();ui_frame(i*600,&in);REPORT[53+i]=ticks()-t;
    }
#ifndef PIN_PROFILE_UEFI
    extern void invite(void);
    invite();
#ifdef BENCH
    REPORT[59]=ui_debug_navigate("app","pocket.0");
    const char *screens[]={"home","games","emulated","apps","store","settings","settings.system","home"};
    for(int i=0;i<8;i++){
        char name[64];snprintf(name,sizeof name,"dashboard.%s",screens[i]);
        REPORT[60+i]=ui_debug_navigate(name,NULL);
        t=ticks();
        for(int j=0;j<3;j++)ui_frame(1000+i*1000+j*400,&in);
        REPORT[70+i]=ticks()-t;
    }
    REPORT[81]=ui_debug_navigate("app","org.pinstant.snake");
    ui_frame(11000,&in);
    extern void nes_catalog_test(void);nes_catalog_test();
    for(int j=1;j<count;j++){
        if(!strcmp(library_format(j),"nes"))continue;
        if(!strcmp(library_format(j),"sfc")){
            if(REPORT[121]<2){unsigned slot=REPORT[121]++;if(cartridge_play(j,240))REPORT[122]|=1u<<slot;}
            continue;
        }
        if(!strcmp(library_format(j),"md")){
            if(REPORT[112]<7){
                unsigned slot=REPORT[112]++,start=ticks();
                if(cartridge_play(j,240))REPORT[113]|=1u<<slot;
                REPORT[114+slot]=ticks()-start;
            }
            continue;
        }
        if(!strcmp(library_format(j),"a26")){
            if(REPORT[110]<9){unsigned slot=REPORT[110]++;if(atari_play(j,160))REPORT[111]|=1u<<slot;}continue;
        }
        if(REPORT[94]>=12)continue;
        unsigned start=ticks(),slot=REPORT[94]++;
        if(gb_play(j,360))REPORT[95]|=1u<<slot;
        REPORT[96+slot]=ticks()-start;
    }
    return;
#endif
#ifdef STANDALONE
    while(!buttons())delay_ms(5);
#else
    t=ticks();
    while(!buttons()&&ticks()-t<144000000)delay_ms(5);
    if(!buttons()||(buttons()&KEY_B))return;
#endif
    unsigned k=buttons();
    release(~0u);
    if(k&X)pin_shell_launch("pocket.0");
    if(k&Y)ui_debug_navigate("app","org.pinstant.snake");
    if(k&START)controls();
#else
    unsigned k;
#endif
    uint64_t epoch=pin_time_us();
    for(;;){
#ifdef PIN_PROFILE_UEFI
        in.text=pc_input_text(ui_text_active());
#endif
        t=ticks();k=buttons();
#ifndef STANDALONE
#ifdef PIN_PROFILE_UEFI
        if(lan_poll(1))break;
#ifdef PIN_DASH_CARTS
        if(!lan_busy())shelf_poll();
#endif
        if(lan_busy()){k=0;in.text=NULL;}
        if(k&EXIT_TO_EFI)break;
        if(k & FN)controls();
#else
        if(k&SELECT)break;
#endif
#endif
        in.held=input(k);
#ifdef PIN_PROFILE_UEFI
        // Drain the adapter between progress frames during a transfer.
        static unsigned notice;
        if(lan_busy()&&t-notice<4800000)continue;
#endif
        ui_frame(600+(long)((pin_time_us()-epoch)/1000),&in);
#ifdef PIN_PROFILE_UEFI
        // Allow the adapter a full polling interval even when a frame
        // took longer than the progress interval on a software renderer.
        notice=ticks();
        unsigned used=notice-t;
        if(!lan_busy()&&used<400000)delay_ms((400000-used)/24000);
#else
        while(ticks()-t<400000);
#endif
    }
}

// Starline's own 8x8 CHR tiles, scaled for the dashboard.
#include "cart.h"
static unsigned art[160][496];
static void sprite(int tile,int x,int y,int z,unsigned *pal){
    const unsigned char *p=cart+16+16384+tile*16;
    for(int j=0;j<8*z;j++)for(int i=0;i<8*z;i++){
        int shift=7-i/z;
        int c=((p[j/z]>>shift)&1)|(((p[j/z+8]>>shift)&1)<<1);
        if(c&&(unsigned)(x+i)<496&&(unsigned)(y+j)<160)art[y+j][x+i]=0xff000000|pal[c];
    }
}
struct pin_image pin_shell_app_art(int index,int kind){
    if(index==count+1)return snake_art(kind);
    if(index||kind==PIN_ART_LOGO)return (struct pin_image){0};
    int w=kind==PIN_ART_HERO?496:kind==PIN_ART_CARD?284:kind==PIN_ART_COVER?106:160;
    int cx=w==496?350:w/2;
    unsigned ice[]={0,0x4a8aff,0x74eeff,0xffffff},gold[]={0,0xf16157,0xffbd44,0xfffcb9};
    unsigned seed=4382;
    for(int y=0;y<160;y++)for(int x=0;x<w;x++){
        int dx=x-cx,dy=y-74,r=dx*dx+dy*dy;
        int a=1200000/(r+6900),b=200000/(r+2400);
        unsigned c=0xff100d23+((a/2)<<16)+(b<<8)+a;
        seed=seed*1664525+1013904223;
        if(seed>>24==0)c=0xff9488ce;
        if(y>100&&dx*dx<(159-y)*3)c=(y/5&1)?0xffffa547:0xffff677c;
        art[y][x]=c;
    }
    sprite(1,cx-32,45,8,ice);
    sprite(2,cx+37,29,3,gold);sprite(2,cx-55,103,2,gold);
    if(w>200){sprite(2,cx-99,53,3,gold);sprite(2,cx+85,97,2,gold);}
    if(w<496)for(int y=1;y<160;y++)memmove(&art[0][0]+y*w,art[y],w*4);
    return (struct pin_image){art[0],w,160};
}
int pin_shell_format_count(void){return pin_shell_system_count();}
int pin_shell_format_get(int i,struct pin_format_info *o){
    if(i<0||i>=pin_shell_format_count())return -1;
    const struct builtin_system *s=&systems[i];
    memset(o,0,sizeof *o);strcpy(o->format,s->format);strcpy(o->name,s->label);
    o->n_engines=1;strcpy(o->engines[0].name,s->engine);
    strcpy(o->engines[0].id,s->id);return 0;
}
int pin_shell_app_tags(int i,char (*tags)[33],int max){
    if(i<0||i>=count||max<=0)return 0;
    strcpy(tags[0],"emulated");return 1;
}
int pin_shell_app_has_tag(int i,const char *tag){
    return i>=0&&i<count&&!strcmp(tag,"emulated");
}
