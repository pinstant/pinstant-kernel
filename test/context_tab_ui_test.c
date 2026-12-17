#define main legacy_sysui_main
#include "sysui_test.c"
#undef main
#include <assert.h>
#include "../src/kernel/os_settings.h"
#include "../src/kernel/sysui_int.h"
#include "../src/kernel/safestop_ui.h"
static void row(unsigned n,unsigned id,unsigned type,unsigned flags,const char *label,const char *value){
 struct pin_context_row*r=&fake_context.rows[n];memset(r,0,sizeof *r);
 r->id=id;r->type=type;r->flags=flags;snprintf(r->label,sizeof r->label,"%s",label);snprintf(r->value,sizeof r->value,"%s",value);
}
static void fixture(void){
 memset(&fake_context,0,sizeof fake_context);fake_context.size=sizeof fake_context;fake_context.count=16;
 strcpy(fake_context.title,"MoonStream live session");
 row(0,0,PIN_CONTEXT_INFO,0,"Connected computer","Media server");
 row(1,0,PIN_CONTEXT_INFO,0,"Stream","1920 x 1080 at 60 fps");
 row(2,9,PIN_CONTEXT_ACTION,PIN_CONTEXT_ROW_F_DISABLED,"Reconnect","Not available while connected");
 row(3,11,PIN_CONTEXT_TOGGLE,PIN_CONTEXT_ROW_F_ON,"Stream audio","");
 row(4,12,PIN_CONTEXT_ACTION,0,"Stream settings","Video and sound");
 for(unsigned n=5;n<15;n++){char label[64];snprintf(label,sizeof label,"App action %u",n);row(n,100+n,PIN_CONTEXT_ACTION,0,label,"");}
 row(15,99,PIN_CONTEXT_ACTION,PIN_CONTEXT_ROW_F_DANGER,"End stream","Return to MoonStream");
 fake_context_present=1;context_selected=context_target=0;
}
static void context_open(void){sysui_open(SYSUI_PAGE_GAME,"MoonStream",SYSUI_CAN_QUIT);press(0);press(K_TAB_NEXT);}
static int choose(void){int a=sysui_frame(t,K_USE,none);t+=16;return a;}
static void panelshot(const char *name,int height){
 int x,y,w,h,p,d;const uint32_t*px=sysui_panel(640,height,&x,&y,&w,&h,&p,&d);
 CHECK(x==0&&w==640&&h==height,"640px panel bounds");char path[200];snprintf(path,sizeof path,"build/context_%s.ppm",name);
 FILE*f=fopen(path,"wb");assert(f);fprintf(f,"P6\n%d %d\n255\n",w,h);
 for(int j=0;j<h;j++)for(int i=0;i<w;i++){uint32_t c=px[j*(p/4)+i];unsigned char rgb[3]={c>>16,c>>8,c};fwrite(rgb,1,3,f);}fclose(f);
}
static unsigned long panel_hash_h(int height){int x,y,w,h,p,d;const uint32_t*px=sysui_panel(640,height,&x,&y,&w,&h,&p,&d);unsigned long k=0;for(int j=0;j<h;j++)for(int i=0;i<w;i++)k=k*31+px[j*(p/4)+i];return k;}
static unsigned long panel_hash(void){int x,y,w,h,p,d;const uint32_t*px=sysui_panel(640,720,&x,&y,&w,&h,&p,&d);unsigned long k=0;for(int j=0;j<h;j++)for(int i=0;i<w;i++)k=k*31+px[j*(p/4)+i];return k;}
int main(void){
 // Preserve all existing Wi-Fi/Devices/Apps/Now Playing tests, absent by default.
 if(legacy_sysui_main())return 1;media_reset();fake_micro_n=0;
 fake_context_present=0;sysui_open(SYSUI_PAGE_GAME,"MoonStream",0);press(0);press(K_TAB_NEXT);panelshot("absent_apps",720);
 CHECK(choose()==SYSUI_ACT_NONE&&!context_selected,"absent context skips to empty Apps without launch");sysui_close();
 fixture();strcpy(fake_context.title,"Flash");context_open();panelshot("short_title",720);sysui_close();
 fixture();context_open();panelshot("present",720);
 CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==11&&context_target==0,"first focus skips INFO/disabled; ON toggle queues OFF and closes");
 fixture();context_open();press(K_DOWN);CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==12,"second actionable row selected");
 fixture();context_open();for(int n=0;n<30;n++)press(K_DOWN);panelshot("scrolled",720);
 CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==99,"scroll reaches final action; danger closes without launch");
 fixture();context_open();press(K_DOWN); // focus12, then reorder it and prepend new actionable ID.
 struct pin_context_row selected=fake_context.rows[4];fake_context.rows[4]=fake_context.rows[3];fake_context.rows[3]=selected;
 step(0,0);CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==12,"focus follows stable row ID across reorder");
 fixture();context_open();press(K_DOWN);fake_context.rows[4].flags|=PIN_CONTEXT_ROW_F_DISABLED;step(0,0);
 CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==11,"disabled current focus repairs to first valid action");
 fixture();context_open();fake_context_present=0;step(0,0);panelshot("removed",720);
 CHECK(choose()==SYSUI_ACT_NONE&&!context_selected&&sysui_active(),"owner removal swallows stale activation instead of Game/Quit");
 press(0);CHECK(quit_game()==SYSUI_ACT_QUIT,"fresh Game activation still works after owner removal");
 fixture();context_open();press(K_RIGHT);CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==11,"Right in the content stays in context");
 fixture();fake_context.rows[3].flags=0;context_open();CHECK(choose()==SYSUI_ACT_CLOSED&&context_target==1,"OFF toggle queues ON");
 fixture();context_open();CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_CLOSED&&!context_selected,"B/Esc closes without action");t+=16;
 fixture();fake_context.count=0;context_open();panelshot("empty",720);CHECK(choose()==SYSUI_ACT_NONE,"empty snapshot has no selection");sysui_close();
 fixture();for(unsigned n=0;n<fake_context.count;n++)fake_context.rows[n].type=PIN_CONTEXT_INFO;
 context_open();for(int n=0;n<12;n++)press(K_DOWN);panelshot("info_only",720);CHECK(choose()==SYSUI_ACT_NONE,"INFO-only rows scroll but never focus/activate");sysui_close();
 // Now Playing remains docked and its controls do not switch tabs or launch apps.
 static int music_owner;struct pin_media_info in={0};in.size=sizeof in;
 in.state=PIN_MEDIA_PLAYING;in.caps=PIN_MEDIA_CAN_PAUSE;strcpy(in.title,"Background music");
 CHECK(!media_update(&music_owner,"context.music",&in,(uint64_t)t*1000),"context media fixture");
 fixture();context_open();panelshot("with_media",720);
 press(K_TAB_PREV);press(K_DOWN);press(K_DOWN);panelshot("media_focus",720);   // past Quit game and Shut down
 CHECK(choose()==SYSUI_ACT_NONE&&!context_selected&&sysui_active(),"Now Playing remains on Game and does not trigger contextual action");
 press(0);press(K_TAB_NEXT);panelshot("back_from_media",720);
 CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==11,"context regains first actionable focus after media tab");
 sysui_close();media_end(&music_owner);
 fixture();strcpy(fake_context.title,"Flash");row(0,42,PIN_CONTEXT_CHOICE,PIN_CONTEXT_CHOICE_INDEX(2),"Render resolution","Automatic|384x216|480x270|640x360|960x540");
 context_open();CHECK(choose()==SYSUI_ACT_NONE&&!context_selected,"choice opens modal without closing game");panelshot("choice_modal",720);
 press(0);press(K_DOWN);CHECK(choose()==SYSUI_ACT_CLOSED&&context_selected==42&&context_target==3,"choice selects requested index");
 fixture();row(0,42,PIN_CONTEXT_CHOICE,0,"Resolution","Auto|High");context_open();CHECK(choose()==SYSUI_ACT_NONE,"choice opens");press(0);CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_NONE&&sysui_active()&&!context_selected,"choice cancel keeps parent panel");t+=16;sysui_close();
 fixture();context_open();panelshot("tall",1080);sysui_close();fake_context_present=0;
 // ---- Settings tab (sysui_settings.c): OS settings for every game and app ----
 // Kernel-owned, last in the strip, and nothing on it can quit or resume the game.
 {struct os_settings os;
 sysui_open(SYSUI_PAGE_SETTINGS,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND|SYSUI_CAN_DASHBOARD);press(0);panelshot("settings",720);
 os_settings_get(&os);CHECK(os.perf_level==PERF_LEVEL_OFF&&os.perf_corner==PERF_CORNER_TOP_RIGHT&&!os_settings_stored(),"new console: overlay off, top right, nothing stored");
 CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"A on Performance overlay opens its choices, never Quit/Suspend");panelshot("settings_level_choices",720);
 press(0);press(K_DOWN);press(K_DOWN);CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"choosing keeps the panel open");
 CHECK(os_settings_perf_level()==PERF_LEVEL_GRAPH&&os_settings_stored(),"level applies at once");panelshot("settings_level_set",720);
 press(0);press(K_DOWN);CHECK(choose()==SYSUI_ACT_NONE,"A on Overlay position opens its choices");panelshot("settings_corner_choices",720);
 press(0);press(K_DOWN);CHECK(choose()==SYSUI_ACT_NONE&&os_settings_perf_corner()==PERF_CORNER_BOTTOM_LEFT,"corner applies at once");
 press(0);CHECK(choose()==SYSUI_ACT_NONE,"choices reopen on the current value");press(0);
 CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_NONE&&sysui_active()&&os_settings_perf_corner()==PERF_CORNER_BOTTOM_LEFT,"B cancels the choices without a change");t+=16;
 press(0);for(int n=0;n<9;n++)press(K_DOWN);for(int n=0;n<9;n++)press(K_UP);
 press(K_DOWN); // leave the focused tab bar for the first setting
 CHECK(choose()==SYSUI_ACT_NONE,"level choices from the first row again");press(0);for(int n=0;n<9;n++)press(K_DOWN);
 CHECK(choose()==SYSUI_ACT_NONE&&os_settings_perf_level()==PERF_LEVEL_FULL,"the last choice is Everything; focus cannot run past it");
 uint32_t gen=os_settings_generation();int x,y,w,h,p,d;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);
 os_settings_set_perf_level(PERF_LEVEL_FPS);step(0,0);sysui_panel(640,720,&x,&y,&w,&h,&p,&d);
 CHECK(d&&os_settings_generation()==gen+1,"a change made elsewhere redraws the open tab");
 press(K_TAB_NEXT);CHECK(choose()==SYSUI_ACT_DASHBOARD,"Settings is the last tab: the next one is Game");
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT);press(0);press(K_TAB_PREV);
 CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"Game's previous tab is Settings");sysui_close();
 fixture();strcpy(fake_context.title,"MoonStream live session");sysui_open(SYSUI_PAGE_SETTINGS,"MoonStream",SYSUI_CAN_QUIT);press(0);panelshot("settings_with_app_tab",720);
 CHECK(choose()==SYSUI_ACT_NONE&&!context_selected,"an app's contextual tab never receives Settings input");sysui_close();fake_context_present=0;
 sysui_open(SYSUI_PAGE_SETTINGS,"",0);press(0);panelshot("settings_tall",1080);sysui_close();
 fixture();strcpy(fake_context.title,"MoonStream");context_open();panelshot("moonstream_title",720);sysui_close();fake_context_present=0;}
 // ---- button hints (sysui_glyph.c): the dashboard's key caps and pad glyphs ----
 // for the input used last, in both themes, on every hint the mini-dash shows.
 {static const char*const sty_name[4]={"keys","xbox","playstation","nintendo"};
 static const int sty_pad[4]={0,1,1,1},sty_val[4]={SYSUI_PAD_XBOX,SYSUI_PAD_XBOX,SYSUI_PAD_PLAYSTATION,SYSUI_PAD_NINTENDO};
 // every row the mini-dash draws (sysui*.c), the dashboard's home row for the
 // side-by-side preview, and the north button for the Dashboard shortcut to come
 static const char*const rows[]={
  "[A|Enter] Play [Y|I] Details [LR|Tab] Tabs [B|Esc] Back",
  "[A|Enter] Select [B|Esc] Resume [LR|Q E] Tabs",
  "[A|Enter] Select [B|Esc] Close [LR|Q E] Tabs",
  "[A|Enter] Change [B|Esc] Close [LR|Q E] Tabs",
  "[A|Enter] Actions [<>|<>] Player [LR|Q E] Tabs",
  "[<>|<>] Seek 10 s [LR|Q E] Tabs [B|Esc] Resume",
  "[<>|<>] Choose [A|Enter] Press [LR|Q E] Tabs [B|Esc] Resume",
  "[A|Enter] Select [<>|<>] Adjust [B|Esc] Back",
  "[A|Enter] Select [VIEW|Tab] Options [B|Esc] Back",
  "[A|Enter] Select [B|Esc] Back [Home|Home] Close",
  "[A|Enter] Choose [B|Esc] Back [<>|<>] Page",
  "[A|Enter] Done [B|Esc] Cancel [RB|] Keyboard",
  "[A|] Type [B|Esc] Cancel [VIEW|Tab] Shift [|Enter] Done",
  "[A|Enter] Select [B|Esc] Cancel",
  "[Y|I] Dashboard [X|R] Extra"};
 enum{NROWS=sizeof rows/sizeof rows[0]};
 for(int th=0;th<2;th++)for(int st=0;st<4;st++){
  char name[64];const char*thn=th?"light":"dark";
  f_theme=th?GUEST_THEME_LIGHT:GUEST_THEME_DARK;f_input_pad=sty_pad[st];f_pad_style=sty_val[st];
  sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND|SYSUI_CAN_DASHBOARD);press(0);
  snprintf(name,sizeof name,"pad_%s_%s_game",sty_name[st],thn);panelshot(name,720);
  {int x,y,w,h,p,d;const uint32_t*px=sysui_panel(640,720,&x,&y,&w,&h,&p,&d);
   unsigned green=th?0x1A7F52:0x48C78E,red=th?0xC62F2F:0xF06464,ng=0,nr=0;
   for(int j=h-84;j<h;j++)for(int i=0;i<w;i++){uint32_t c=px[j*(p/4)+i]&0xFFFFFF;ng+=c==green;nr+=c==red;}
   if(st==1)CHECK(ng>300&&nr>300,"Xbox pad: A in a green circle and B in a red circle, the dashboard's status colours");
   else CHECK(!ng&&!nr,"keyboard, PlayStation and Nintendo hints carry no Xbox colours");}
  sysui_close();
  sysui_open(SYSUI_PAGE_SETTINGS,"Doom",SYSUI_CAN_QUIT);press(0);
  snprintf(name,sizeof name,"pad_%s_%s_settings",sty_name[st],thn);panelshot(name,720);choose();
  snprintf(name,sizeof name,"pad_%s_%s_picker",sty_name[st],thn);panelshot(name,720);
  sysui_frame(t,K_ESC,none);t+=16;sysui_frame(t,0,none);t+=16;
  // the gallery: every hint row, drawn straight onto the panel
  {int x,y,w,h,p,d;uint32_t*px=(uint32_t*)sysui_panel(640,720,&x,&y,&w,&h,&p,&d);
   struct surf s={px,w,h,p/4};su_fill(&s,0,0,w,h,SU_CARBON);
   for(int r=0;r<NROWS;r++){
    int end=su_hint_row(&s,SU_MX,30+r*46,SU_PW-SU_MX,rows[r]);
    CHECK(end<=SU_PW-SU_MX,"every hint row fits the panel for every input");
    CHECK(end>SU_MX+40,"every hint row draws something for every input");}
   snprintf(name,sizeof name,"build/context_pad_%s_%s_rows.ppm",sty_name[st],thn);
   FILE*f=fopen(name,"wb");assert(f);fprintf(f,"P6\n%d %d\n255\n",w,NROWS*46+14);
   for(int j=0;j<NROWS*46+14;j++)for(int i=0;i<w;i++){uint32_t c=px[j*(p/4)+i];unsigned char rgb[3]={c>>16,c>>8,c};fwrite(rgb,1,3,f);}fclose(f);}
  sysui_close();}
 // ---- first tab: Dashboard / Quit game, no Suspend; Y goes to the dashboard ----
 f_theme=-1;f_input_pad=1;f_pad_style=SYSUI_PAD_XBOX;
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND|SYSUI_CAN_DASHBOARD);press(0);panelshot("first_tab",720);
 CHECK(sysui_frame(t,K_NORTH,none)==SYSUI_ACT_DASHBOARD&&!sysui_active(),"Y on the Game tab is the Dashboard row's action");t+=16;sysui_frame(t,0,none);t+=16;
 sysui_open(SYSUI_PAGE_SETTINGS,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_DASHBOARD);press(0);
 CHECK(sysui_frame(t,K_NORTH,none)==SYSUI_ACT_DASHBOARD,"Y works from any tab");t+=16;sysui_frame(t,0,none);t+=16;
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_DASHBOARD);press(0);
 {unsigned char ki[8]={0,0,0x0C,0,0,0,0,0};CHECK(sysui_frame(t,0,ki)==SYSUI_ACT_DASHBOARD,"I on a keyboard is Y");t+=16;sysui_frame(t,0,none);t+=16;}
 sysui_open(SYSUI_PAGE_GAME,"Threaded",SYSUI_CAN_QUIT);press(0);panelshot("first_tab_threaded",720);
 CHECK(sysui_frame(t,K_NORTH,none)==SYSUI_ACT_NONE&&sysui_active(),"Y does nothing for a game that can't go to the dashboard");t+=16;sysui_frame(t,0,none);t+=16;sysui_close();
 sysui_open(SYSUI_PAGE_SETTINGS,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_DASHBOARD);press(0);choose();
 CHECK(sysui_frame(t,K_NORTH,none)==SYSUI_ACT_NONE&&sysui_active(),"Y is not taken while a picker is open");t+=16;sysui_frame(t,0,none);t+=16;sysui_close();
 // ---- Quit game asks first ----
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND|SYSUI_CAN_DASHBOARD);press(0);press(K_DOWN);
 CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"Quit game opens a question, it does not quit");t+=16;sysui_frame(t,0,none);t+=16;panelshot("quit_confirm",720);
 CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"Cancel is focused first and goes back");t+=16;sysui_frame(t,0,none);t+=16;
 CHECK(choose()==SYSUI_ACT_NONE,"back on the Game tab, Quit game asks again");t+=16;sysui_frame(t,0,none);t+=16;
 CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_NONE&&sysui_active(),"B leaves the question, not the panel");t+=16;sysui_frame(t,0,none);t+=16;
 choose();t+=16;sysui_frame(t,0,none);t+=16;press(K_DOWN);
 CHECK(choose()==SYSUI_ACT_QUIT&&!sysui_active(),"Quit game on the question quits");t+=16;sysui_frame(t,0,none);t+=16;
 sysui_open(SYSUI_PAGE_GAME,"Threaded",SYSUI_CAN_QUIT);press(0);choose();t+=16;sysui_frame(t,0,none);t+=16;panelshot("quit_confirm_no_resume",720);sysui_close();
 // ---- Shut down: always on the first tab; one screen with Restart; save-first ----
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND|SYSUI_CAN_DASHBOARD);press(0);panelshot("first_tab_power",720);
 press(K_DOWN);press(K_DOWN);CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"Shut down opens the power screen");t+=16;sysui_frame(t,0,none);t+=16;panelshot("power_game",720);
 CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_NONE&&sysui_active(),"B leaves the power screen");t+=16;sysui_frame(t,0,none);t+=16;
 choose();t+=16;sysui_frame(t,0,none);t+=16;
 CHECK(choose()==SYSUI_ACT_SHUTDOWN&&!sysui_active(),"Shut down on the power screen asks for the save-first shut down");t+=16;sysui_frame(t,0,none);t+=16;
 sysui_open(SYSUI_PAGE_GAME,"vkQuake",SYSUI_CAN_QUIT);press(0);press(K_DOWN);choose();t+=16;sysui_frame(t,0,none);t+=16;panelshot("power_no_resume",720);
 press(K_DOWN);CHECK(choose()==SYSUI_ACT_RESTART,"Restart is on the same screen");t+=16;sysui_frame(t,0,none);t+=16;
 sysui_open(SYSUI_PAGE_GAME,"",0);press(0);panelshot("first_tab_no_game",720);
 CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"with no game running Shut down is still there");t+=16;sysui_frame(t,0,none);t+=16;panelshot("power_no_game",720);sysui_close();
 // ---- Settings > Home button keys: a list of toggles ----
 sysui_open(SYSUI_PAGE_SETTINGS,"Doom",SYSUI_CAN_QUIT);press(0);panelshot("settings_home_row",720);
 press(K_DOWN);press(K_DOWN);CHECK(choose()==SYSUI_ACT_NONE&&sysui_active(),"Home button keys opens its list");t+=16;sysui_frame(t,0,none);t+=16;panelshot("home_keys",720);
 CHECK(os_settings_home_key(OS_HOME_WINDOWS)&&os_settings_home_key(OS_HOME_EDIT_HOME)&&os_settings_home_key(OS_HOME_AC_HOME),"all three on by default");
 choose();t+=16;sysui_frame(t,0,none);t+=16;CHECK(!os_settings_home_key(OS_HOME_WINDOWS)&&sysui_active(),"A switches the focused key and the list stays open");
 press(K_DOWN);choose();t+=16;sysui_frame(t,0,none);t+=16;CHECK(!os_settings_home_key(OS_HOME_EDIT_HOME),"Home key off");
 press(K_DOWN);choose();t+=16;sysui_frame(t,0,none);t+=16;CHECK(os_settings_home_key(OS_HOME_AC_HOME),"the last one stays on");panelshot("home_keys_last",720);
 press(K_UP);press(K_UP);choose();t+=16;sysui_frame(t,0,none);t+=16;press(K_DOWN);choose();t+=16;sysui_frame(t,0,none);t+=16;
 CHECK(os_settings_home_key(OS_HOME_WINDOWS)&&os_settings_home_key(OS_HOME_EDIT_HOME),"and back on");
 CHECK(sysui_frame(t,K_ESC,none)==SYSUI_ACT_NONE&&sysui_active(),"B goes back to Settings");t+=16;sysui_frame(t,0,none);t+=16;sysui_close();
 // ---- Status tab: a system update's restart is waiting for a game ----
 {struct sysui_sys keep=f_sys;char line[96];
  safestop_wait_text(SS_FAIL_NOSNAPSHOT,"vkQuake",line,sizeof line);CHECK(!strcmp(line,"Restarts when vkQuake is closed"),"the notice for a game that can't be suspended");
  safestop_wait_text(SS_FAIL_FULL,"Doom",line,sizeof line);CHECK(!strcmp(line,"Doom could not be saved. Close it to restart"),"the notice for a save that failed");
  safestop_wait_text(SS_FAIL_WRITE,"",line,sizeof line);CHECK(strstr(line,"the game"),"no title: 'the game'");
  char tiny[8];safestop_wait_text(SS_FAIL_NOSNAPSHOT,"A very long game title indeed",tiny,sizeof tiny);CHECK(strlen(tiny)==7,"the text is cut to the buffer");
  sysui_open(SYSUI_PAGE_STATUS,"vkQuake",SYSUI_CAN_QUIT);press(0);panelshot("status_plain",720);
  unsigned long before=panel_hash(),after;
  f_sys.stop_wait=SS_FAIL_NOSNAPSHOT;strcpy(f_sys.stop_title,"vkQuake");sysui_close();
  sysui_open(SYSUI_PAGE_STATUS,"vkQuake",SYSUI_CAN_QUIT);press(0);panelshot("status_update_waiting",720);
  after=panel_hash();CHECK(before!=after,"the Status tab shows the waiting update");
  f_sys.stop_wait=SS_FAIL_FULL;strcpy(f_sys.stop_title,"Doom");sysui_close();
  sysui_open(SYSUI_PAGE_STATUS,"Doom",SYSUI_CAN_QUIT|SYSUI_CAN_SUSPEND);press(0);panelshot("status_update_waiting_unsaved",720);
  sysui_close();f_sys=keep;}
 // ---- the Devices tab does not flash: no redraw without a visible change, and no redraw in the buffer on screen ----
 {int x,y,w,h,p,d,redraws=0;const uint32_t*px,*shown;static uint32_t copy[640*720];
  uint32_t kb=inputdev_connect("flk:kbd",IDEV_KEYBOARD,IDEV_USB,0,0x46d,0x404d,"K400 Plus",1);
  uint32_t ms=inputdev_connect("flk:mouse",IDEV_MOUSE,IDEV_USB,1,0x46d,0x404d,"K400 Plus touchpad",1);
  uint32_t pd=inputdev_connect("flk:pad",IDEV_PAD,IDEV_USB,0,0x45e,0x28e,"Xbox 360 pad",1);
  uint32_t bp=inputdev_connect("flk:btpad",IDEV_PAD,IDEV_BT,1,0x57e,0x2009,"Pro Controller",1);
  struct bt_device_info keep_bt[2];memcpy(keep_bt,fake_bt,sizeof keep_bt);memset(fake_bt,0,sizeof fake_bt);
  fake_bt[0].addr[0]=1;strcpy(fake_bt[0].name,"Pro Controller");fake_bt[0].connected=fake_bt[0].paired=fake_bt[0].supported=1;fake_bt[0].input_id=bp;
  CHECK(kb&&ms&&pd&&bp,"four devices registered");
  f_theme=-1;f_input_pad=1;f_pad_style=SYSUI_PAD_XBOX;
  sysui_open(SYSUI_PAGE_DEVICES,"Doom",SYSUI_CAN_QUIT);press(0);
  shown=sysui_panel(640,720,&x,&y,&w,&h,&p,&d);panelshot("devices_steady",720);
#define FRAME() do{sysui_frame(t,0,none);t+=16;px=sysui_panel(640,720,&x,&y,&w,&h,&p,&d);\
   if(d){redraws++;CHECK(px!=shown,"a redraw goes into the buffer that is not on screen");\
    CHECK(!memcmp(shown,copy,sizeof copy),"and the picture on screen is not touched while it does");\
    int rows_px=0,top_same=!memcmp(px,copy,640*240*4);for(int i=640*260;i<640*720;i++)rows_px+=px[i]==SU_GRAPHITE||px[i]==SU_SLATE;\
    CHECK(rows_px>640*60,"the new picture has its rows: never blank or half drawn");CHECK(top_same,"the header and tab strip do not move");\
    shown=px;}\
   memcpy(copy,shown,sizeof copy);}while(0)
  memcpy(copy,shown,sizeof copy);
  // nothing happens for two seconds
  redraws=0;for(int f=0;f<125;f++)FRAME();
  CHECK(redraws==0,"an idle Devices tab is not redrawn (it was, ten times a second)");
  // a touchpad streams movement, a keyboard is typed on, a mouse button is clicked: none of it is shown here
  for(int f=0;f<125;f++){inputdev_mouse(ms,f%7-3,f%5-2,0,f%40==0);
   uint8_t rep[8]={0,0,(uint8_t)(f%20<10?0x04+f%20:0),0,0,0,0,0};inputdev_keyboard(kb,rep);FRAME();}
  CHECK(redraws==0,"mouse movement and typing do not redraw the Devices tab");
  // Bluetooth status that the list does not show (a refresh with the same values, another serial of the same notice)
  for(int f=0;f<60;f++){struct bt_device_info same=fake_bt[0];fake_bt[0]=same;FRAME();}
  CHECK(redraws==0,"a Bluetooth refresh with nothing new does not redraw");
  // things the list does show: one redraw each, into the other buffer, complete
  inputdev_disconnect(pd);FRAME();CHECK(redraws==1,"a pad unplugged: one redraw");FRAME();FRAME();CHECK(redraws==1,"and then still");
  panelshot("devices_pad_gone",720);
  pd=inputdev_connect("flk:pad",IDEV_PAD,IDEV_USB,0,0x45e,0x28e,"Xbox 360 pad",1);FRAME();CHECK(redraws==2,"plugged back in: one redraw");
  fake_bt[0].connected=0;fake_bt[0].state=1;inputdev_disconnect(bp);FRAME();CHECK(redraws==3,"a Bluetooth pad reconnecting: one redraw");
  fake_bt[0].connected=1;fake_bt[0].state=0;bp=inputdev_connect("flk:btpad",IDEV_PAD,IDEV_BT,1,0x57e,0x2009,"Pro Controller",1);fake_bt[0].input_id=bp;
  FRAME();CHECK(redraws==4,"connected again: one redraw");
  inputdev_assign(pd,3);FRAME();CHECK(redraws==5,"a player change made elsewhere shows");
  f_pair_prompt=1;FRAME();CHECK(redraws==6,"a pairing prompt shows");f_pair_prompt=0;FRAME();CHECK(redraws==7,"and goes");
  // focus and order survive all of that
  sysui_frame(t,K_DOWN,none);t+=16;sysui_frame(t,0,none);t+=16;sysui_frame(t,K_DOWN,none);t+=16;sysui_frame(t,0,none);t+=16;
  px=sysui_panel(640,720,&x,&y,&w,&h,&p,&d);shown=px;memcpy(copy,shown,sizeof copy);redraws=0;
  unsigned long focused=panel_hash();
  inputdev_disconnect(pd);FRAME();pd=inputdev_connect("flk:pad",IDEV_PAD,IDEV_USB,0,0x45e,0x28e,"Xbox 360 pad",1);inputdev_assign(pd,3);FRAME();
  CHECK(redraws==2&&panel_hash()==focused,"a device going and coming back leaves the list, its order and the focus as they were");
  for(int f=0;f<60;f++)FRAME();CHECK(redraws==2,"and the tab is still again");
#undef FRAME
  sysui_close();inputdev_disconnect(kb);inputdev_disconnect(ms);inputdev_disconnect(pd);inputdev_disconnect(bp);memcpy(fake_bt,keep_bt,sizeof fake_bt);}
 // ---- the Devices list: what each row is, where it is listed, the scan button, and failures ----
 {struct bt_device_info keep_bt[8];int keep_n=fake_bt_n;memcpy(keep_bt,fake_bt,sizeof keep_bt);
  // only this block's devices (earlier blocks leave theirs plugged in)
  {static struct input_device all[INPUTDEV_MAX];int n=inputdev_list(all,INPUTDEV_MAX,1);for(int i=0;i<n;i++)inputdev_disconnect(all[i].id);}
  uint32_t kb=inputdev_connect("dl:kbd",IDEV_KEYBOARD,IDEV_USB,0,0x46d,0x404d,"K400 Plus",1);
  uint32_t bp=inputdev_connect("dl:btpad",IDEV_PAD,IDEV_BT,1,0x54c,0x9cc,"DualShock 4",1);
#define BT(i,a,nm,pa,co,st,fa,stage,code,ord,id) do{memset(&fake_bt[i],0,sizeof fake_bt[i]);fake_bt[i].addr[0]=a;strcpy(fake_bt[i].name,nm);fake_bt[i].paired=pa;fake_bt[i].connected=co;fake_bt[i].state=st;fake_bt[i].failed=fa;fake_bt[i].fail_stage=stage;fake_bt[i].fail_code=code;fake_bt[i].found_order=ord;fake_bt[i].supported=1;fake_bt[i].input_id=id;}while(0)
  // the stack lists saved devices first and found ones after: the list must not
  BT(0,1,"DualShock 4",1,1,0,0,0,0,0,bp);          // connected
  BT(1,2,"Old headset pad",1,0,0,0,0,0,0,0);       // known, not connected
  BT(2,3,"8BitDo Pro 2",0,0,0,1,BT_FAIL_AUTH,0x05,1,0);   // tried, failed, never paired
  BT(3,4,"Pro Controller",0,0,0,0,0,0,2,0);        // new
  BT(4,5,"Wireless keyboard",0,0,0,0,0,0,3,0);     // new, found later
  fake_bt_n=5;
  static const char*const sty_name2[4]={"xbox","playstation","nintendo","keyboard"};
  static const int sty_val2[4]={SYSUI_PAD_XBOX,SYSUI_PAD_PLAYSTATION,SYSUI_PAD_NINTENDO,SYSUI_PAD_XBOX},sty_pad2[4]={1,1,1,0};
  for(int th=0;th<2;th++)for(int st=0;st<4;st++){
   char name[64];f_theme=th?GUEST_THEME_LIGHT:GUEST_THEME_DARK;f_input_pad=sty_pad2[st];f_pad_style=sty_val2[st];
   sysui_open(SYSUI_PAGE_DEVICES,"Doom",SYSUI_CAN_QUIT);press(0);press(K_USE);press(0);   // a scan was run: nearby devices are listed
   snprintf(name,sizeof name,"devlist_states_%s_%s",sty_name2[st],th?"light":"dark");panelshot(name,1080);
   // each state has its tint, and the order is new, failed, connected, known
   {int x,y,w,h,p,d;const uint32_t*px=sysui_panel(640,1080,&x,&y,&w,&h,&p,&d);
    uint32_t want[4]={su_mix(SU_GRAPHITE,SU_NEW,th?60:84),su_mix(SU_GRAPHITE,SU_ERROR,th?40:64),su_mix(SU_GRAPHITE,SU_SUCCESS,th?40:64),SU_GRAPHITE};
    int first[4]={-1,-1,-1,-1},n[4]={0,0,0,0};
    for(int j=340;j<h-90;j++){uint32_t c=px[j*(p/4)+592]&0xFFFFFF;for(int k=0;k<4;k++)if(c==(want[k]&0xFFFFFF)){n[k]++;if(first[k]<0)first[k]=j;}}
    CHECK(n[0]>100&&n[1]>50&&n[2]>100&&n[3]>50,"new, failed, connected and known rows each have their own background");
    CHECK(first[0]<first[1]&&first[1]<first[2]&&first[2]<first[3],"listed in that order: new at the top");
    CHECK(want[0]!=want[1]&&want[1]!=want[2]&&want[2]!=want[3]&&want[0]!=want[2],"the four backgrounds differ in this theme");}
   // the failed device: why, above what to do, and "Try again" because it never connected
   press(K_DOWN);press(K_DOWN);press(K_DOWN);press(K_USE);
   snprintf(name,sizeof name,"devlist_failed_%s_%s",sty_name2[st],th?"light":"dark");panelshot(name,1080);
   bt_action_addr[0]=0;press(K_USE);press(K_DOWN);press(K_USE);CHECK(bt_action_addr[0]==3&&bt_actions==BT_DEVICE_CONNECT,"the third row is the failed device (after the two new ones), and Try again connects it");
   sysui_close();}
  f_theme=-1;f_input_pad=1;f_pad_style=SYSUI_PAD_XBOX;
  // plain sentences for the stack's codes; never empty, never the code alone
  {char why[160],other[160];static const struct{int stage,code;const char*has;}m[]={
    {BT_FAIL_TIMEOUT,0,"too long"},{BT_FAIL_START,0,"Too many"},{BT_FAIL_CONNECT,0x04,"did not answer"},{BT_FAIL_AUTH,0x05,"PIN"},
    {BT_FAIL_AUTH,0x06,"no longer remembers"},{BT_FAIL_DROPPED,0x08,"out of range"},{BT_FAIL_CONNECT,0x09,"Too many"},
    {BT_FAIL_CONNECT,0x0F,"refused"},{BT_FAIL_CONNECT,0x0E,"refused"},{BT_FAIL_DROPPED,0x13,"ended the connection"},
    {BT_FAIL_CONNECT,0x11,"not supported"},{BT_FAIL_PAIR,0x18,"refused"},{BT_FAIL_PAIR,0x29,"rejected"},{BT_FAIL_DROPPED,0x22,"lost"}};
   for(unsigned i=0;i<sizeof m/sizeof m[0];i++){su_bt_fail_text(m[i].stage,m[i].code,why,sizeof why);CHECK(strstr(why,m[i].has)!=0,"a known failure has its own sentence");CHECK(!strstr(why,"0x"),"without the raw code in it");}
   for(int st=0;st<8;st++)for(int c=0;c<256;c++){su_bt_fail_text(st,c,why,sizeof why);CHECK(strlen(why)>20&&strlen(why)<150,"every code and stage gets a sentence that fits");}
   su_bt_fail_text(BT_FAIL_AUTH,0xEE,why,sizeof why);su_bt_fail_text(BT_FAIL_CONNECT,0xEE,other,sizeof other);CHECK(strcmp(why,other),"an unknown code still says whether pairing or connecting failed");
   su_bt_fail_text(BT_FAIL_AUTH,0x05,why,4);CHECK(strlen(why)==3,"a short buffer is respected");}

  // a scan, with devices turning up over time
  {int x,y,w,h,p,d,redraws=0,spins=0;const uint32_t*px;unsigned long last=0,now;
   BT(0,1,"DualShock 4",1,1,0,0,0,0,0,bp);BT(1,2,"Old headset pad",1,0,0,0,0,0,0,0);fake_bt_n=2;f_scanning=0;
   sysui_open(SYSUI_PAGE_DEVICES,"Doom",SYSUI_CAN_QUIT);press(0);panelshot("devlist_scan_0_before",1080);
   unsigned long before_button=0;px=sysui_panel(640,1080,&x,&y,&w,&h,&p,&d);for(int j=285;j<345;j++)for(int i=60;i<330;i++)before_button=before_button*31+px[j*(p/4)+i];
   f_scan_live=1;press(K_USE);press(0);panelshot("devlist_scan_1_started",1080);
   // the button is the same row at the same place: its left part (the label) has not moved; only its right end changed
   {unsigned long k=0;px=sysui_panel(640,1080,&x,&y,&w,&h,&p,&d);for(int j=285;j<345;j++)for(int i=60;i<330;i++)k=k*31+px[j*(p/4)+i];CHECK(k==before_button,"the scan button stays in place and the same size while it scans");}
   // focus on the known pad (the last row), then devices appear above it
   press(K_DOWN);press(K_DOWN);press(K_DOWN);
   int scans_before=bt_scans;
   for(int f=0;f<190;f++){
    if(f==30){BT(2,4,"Pro Controller",0,0,0,0,0,0,1,0);fake_bt_n=3;}
    if(f==80){BT(3,5,"Wireless keyboard",0,0,0,0,0,0,2,0);fake_bt_n=4;}
    if(f==130){BT(4,6,"Bluetooth device",0,0,0,0,0,0,3,0);fake_bt_n=5;}
    sysui_frame(t,0,none);t+=16;px=sysui_panel(640,1080,&x,&y,&w,&h,&p,&d);
    if(d){redraws++;now=panel_hash_h(1080);if(now!=last)spins++;last=now;}
    if(f==20)panelshot("devlist_scan_2_spin_a",1080);
    if(f==27)panelshot("devlist_scan_2_spin_b",1080);
    if(f==34)panelshot("devlist_scan_3_first_found",1080);
    if(f==84)panelshot("devlist_scan_4_second_found",1080);
    if(f==134)panelshot("devlist_scan_5_third_found",1080);}
   CHECK(redraws>=25&&redraws<=40,"while scanning the panel redraws for the spinner about ten times a second, no more");
   CHECK(spins>=20,"and the spinner really turns");
   // whose row has the focus now? open it: still the pad the user was on, three rows further down
   sysui_frame(t,K_USE,none);t+=16;sysui_frame(t,0,none);t+=16;sysui_frame(t,K_USE,none);t+=16;sysui_frame(t,0,none);t+=16;
   CHECK(bt_action_addr[0]==2&&bt_actions==BT_DEVICE_CONNECT,"new devices arriving above do not take the focus off the user's row");
   // new rows in the order found, under the button; a row never changes place because another arrived
   BT(4,6,"Bluetooth device",0,0,0,0,0,0,3,0);
   {unsigned long a,b;press(0);a=panel_hash_h(1080);struct bt_device_info sw=fake_bt[2];fake_bt[2]=fake_bt[4];fake_bt[4]=sw;press(0);b=panel_hash_h(1080);CHECK(a==b,"the order the stack reports devices in (it changes with signal reports) does not reorder the list");}
   // pressing the button while it scans does not start another scan (that would empty the list)
   for(int i=0;i<8;i++)press(K_UP);press(K_USE);CHECK(bt_scans==scans_before,"the scan button does nothing but say so while a scan runs");panelshot("devlist_scan_6_pressed_while_scanning",1080);
   // the scan ends: the spinner goes, "Scan again" is there, and the tab is still
   f_scanning=0;f_scan_live=0;press(0);panelshot("devlist_scan_7_done",1080);redraws=0;
   for(int f=0;f<125;f++){sysui_frame(t,0,none);t+=16;sysui_panel(640,1080,&x,&y,&w,&h,&p,&d);redraws+=d;}
   CHECK(redraws==0,"after the scan nothing redraws: no spinner, no flashing");
   press(K_USE);CHECK(bt_scans==scans_before+1,"Scan again starts a new scan");
   sysui_close();}

  // failure -> the reason -> Try again -> success
  {BT(0,1,"DualShock 4",1,1,0,0,0,0,0,bp);BT(1,4,"Pro Controller",0,0,0,0,0,0,1,0);BT(2,2,"Old headset pad",1,0,0,0,0,0,0,0);fake_bt_n=3;f_scanning=0;
   sysui_open(SYSUI_PAGE_DEVICES,"Doom",SYSUI_CAN_QUIT);press(0);press(K_USE);press(0);press(K_DOWN);panelshot("devlist_flow_0_new",1080);
   bt_actions=0;press(K_USE);panelshot("devlist_flow_1_pair",1080);CHECK(bt_actions==BT_DEVICE_CONNECT&&bt_action_addr[0]==4,"pairing the new device is asked for (OK pairs at once)");
   fake_bt[1].state=1;press(0);panelshot("devlist_flow_2_connecting",1080);
   {unsigned long a=panel_hash_h(1080);(void)a;}
   fake_bt[1].state=0;fake_bt[1].failed=1;fake_bt[1].fail_stage=BT_FAIL_CONNECT;fake_bt[1].fail_code=0x04;press(0);panelshot("devlist_flow_3_failed",1080);
   // the focus went with the row (it is still first: nothing else is new)
   press(K_USE);panelshot("devlist_flow_4_reason",1080);
   bt_actions=0;press(K_DOWN);press(K_UP);press(K_USE);press(K_DOWN);press(K_USE);CHECK(bt_actions==BT_DEVICE_CONNECT&&bt_action_addr[0]==4,"Try again asks for the connection again");
   fake_bt[1].failed=0;fake_bt[1].state=1;press(0);panelshot("devlist_flow_5_trying",1080);
   uint32_t np=inputdev_connect("dl:pro",IDEV_PAD,IDEV_BT,2,0x57e,0x2009,"Pro Controller",1);
   fake_bt[1].state=0;fake_bt[1].connected=fake_bt[1].paired=1;fake_bt[1].input_id=np;press(0);panelshot("devlist_flow_6_connected",1080);
   // connected: opening it offers Disconnect and Forget, no error
   press(K_USE);panelshot("devlist_flow_7_connected_actions",1080);bt_actions=0;press(K_USE);CHECK(bt_actions==BT_DEVICE_DISCONNECT&&bt_action_addr[0]==4,"the focus followed the device from new to failed to connected");
   // a device that was paired before and fails keeps "Reconnect"
   fake_bt[2].failed=1;fake_bt[2].fail_stage=BT_FAIL_TIMEOUT;press(0);panelshot("devlist_flow_8_known_failed",1080);
   sysui_close();inputdev_disconnect(np);}
#undef BT
  inputdev_disconnect(kb);inputdev_disconnect(bp);memcpy(fake_bt,keep_bt,sizeof keep_bt);fake_bt_n=keep_n;f_scanning=0;}
 // ---- which input the hints follow: only the start of a deliberate use ----
 {struct su_follow f={0};int held=0,flips=0,was;
  CHECK(su_follow_input(&f,0,0)==0,"nothing used: keyboard caps");
  CHECK(su_follow_input(&f,0,1)==1&&su_follow_input(&f,0,1)==1,"a pad button: pad glyphs, and they stay while it is held");
  CHECK(su_follow_input(&f,1,1)==0,"a key pressed while the button is still held: key caps");
  CHECK(su_follow_input(&f,1,1)==0&&su_follow_input(&f,1,0)==0&&su_follow_input(&f,0,0)==0,"holding and letting go changes nothing");
  // a stick resting at the edge of the threshold trembles: one push, not sixty
  was=f.pad;for(int i=0;i<120;i++){int lx=20000+(i%2?300:-300);int now=su_follow_input(&f,i%10==0,su_stick_pushed(&held,lx,0));flips+=now!=was;was=now;}
  CHECK(flips<=24,"typing beside a trembling stick: the hints change with the typing, not with the tremble");
  held=0;memset(&f,0,sizeof f);flips=0;was=0;
  for(int i=0;i<120;i++){int now=su_follow_input(&f,0,su_stick_pushed(&held,20000+(i%2?300:-300),0));flips+=now!=was;was=now;}
  CHECK(flips==1,"a trembling stick alone switches once");
  held=0;CHECK(!su_stick_pushed(&held,15000,-15000)&&su_stick_pushed(&held,0,-20001)&&su_stick_pushed(&held,0,-12000)&&!su_stick_pushed(&held,0,-11999),
        "the stick counts past 20000 and until it is back under 12000");
  held=0;memset(&f,0,sizeof f);flips=0;was=0;
  for(int i=0;i<600;i++){int now=su_follow_input(&f,0,su_stick_pushed(&held,(i*37)%9000-4500,(i*53)%9000-4500));flips+=now!=was;was=now;}
  CHECK(flips==0,"an idle stick's drift never switches the hints");}
 // live switching: the panel redraws the frame after the other device is used
 f_theme=-1;f_input_pad=1;f_pad_style=SYSUI_PAD_XBOX;
 sysui_open(SYSUI_PAGE_GAME,"Doom",SYSUI_CAN_QUIT);press(0);
 {int x,y,w,h,p,d;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);sysui_frame(t,0,none);t+=16;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);
  CHECK(!d,"nothing to redraw while the same pad stays in use");
  f_input_pad=0;sysui_frame(t,0,none);t+=16;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);CHECK(d,"a key press switches the hints to key caps at once");
  f_input_pad=1;f_pad_style=SYSUI_PAD_PLAYSTATION;sysui_frame(t,0,none);t+=16;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);CHECK(d,"another pad switches the hints to its glyphs at once");
  sysui_frame(t,0,none);t+=16;sysui_panel(640,720,&x,&y,&w,&h,&p,&d);CHECK(!d,"and then it is still again");}
 sysui_close();f_pad_style=SYSUI_PAD_XBOX;}
 puts(fails?"context UI failures":"context UI: optional tabs, INFO/disabled focus, stable IDs, scroll/actions/toggle targets, owner/empty lifecycle and the OS Settings tab passed");return fails!=0;
}
