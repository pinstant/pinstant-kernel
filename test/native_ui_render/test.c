/* Production renderer and OS drawing/font/theme verification. */
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native_ui_render.h"
#include "pin_abi.h"
#include "sysui_draw.h"
#include "guest.h"
#define W 1280
#define H 720
#define STRIDE (W+7)
#define GUARD 0xdecafbadU
static uint32_t storage[H*STRIDE+2];
static struct pin_ui_item items[64];
static unsigned count;
static void add(unsigned type,unsigned flags,int x,int y,int w,int h,const char*l,const char*v,unsigned amount){
 struct pin_ui_item*i=&items[count++];memset(i,0,sizeof *i);
 i->type=type;i->flags=flags;i->x=x;i->y=y;i->w=w;i->h=h;i->amount=amount;
 snprintf(i->label,sizeof i->label,"%s",l);snprintf(i->value,sizeof i->value,"%s",v);
}
static void guards(void){
 assert(storage[0]==GUARD&&storage[H*STRIDE+1]==GUARD);
 for(int y=0;y<H;y++)for(int x=W;x<STRIDE;x++)assert(storage[1+y*STRIDE+x]==GUARD);
}
static void seed(void){for(unsigned n=0;n<sizeof storage/sizeof *storage;n++)storage[n]=GUARD;}
static void scene(void){
 count=0;
 add(PIN_UI_TITLE,0,48,30,880,72,"MoonStream","Your games, streamed from your PC",0);
 add(PIN_UI_STATUS,PIN_UI_F_PRIMARY,1000,48,230,32,"Ready to stream","",0);
 add(PIN_UI_PANEL,0,40,124,760,520,"","",0);
 add(PIN_UI_LABEL,0,64,148,700,40,"Your computers","",0);
 add(PIN_UI_ROW,0,64,204,712,66,"Media server","Online - 192.168.0.10",0);
 add(PIN_UI_FIELD,PIN_UI_F_FOCUSED,64,286,712,82,"Pairing PIN","0742",0);
 add(PIN_UI_TOGGLE,PIN_UI_F_ON,64,386,712,64,"Low latency audio","",0);
 add(PIN_UI_BUTTON,PIN_UI_F_PRIMARY|PIN_UI_F_FOCUSED,64,480,340,68,"Connect","",0);
 add(PIN_UI_BUTTON,0,420,480,356,68,"Add computer","",0);
 add(PIN_UI_PROGRESS,0,64,570,712,48,"Preparing encrypted connection","",640);
 add(PIN_UI_PANEL,0,824,124,408,520,"","",0);
 add(PIN_UI_LABEL,0,848,148,360,40,"Stream preferences","",0);
 add(PIN_UI_ROW,0,844,204,364,62,"Resolution","1920 x 1080",0);
 add(PIN_UI_ROW,0,844,278,364,62,"Frame rate","60 fps",0);
 add(PIN_UI_SEPARATOR,0,848,362,360,4,"","",0);
 add(PIN_UI_STATUS,PIN_UI_F_MUTED,848,392,360,84,"Settings follow this console's theme.","Use your gamepad or keyboard.",0);
 add(PIN_UI_BUTTON,PIN_UI_F_DANGER,848,502,360,60,"Forget computer","",0);
 add(PIN_UI_BUTTON,PIN_UI_F_DISABLED,848,574,360,46,"Host unavailable","",0);
 add(PIN_UI_STATUS,PIN_UI_F_MUTED,48,674,1184,32,"A Select     B Back     Home Console menu","",0);
}
static uint64_t hash(void){uint64_t n=1469598103934665603ULL;for(int y=0;y<H;y++)for(int x=0;x<W;x++){n^=storage[1+y*STRIDE+x];n*=1099511628211ULL;}return n;}
static void image(const char*dir,const char*name){char path[1024];snprintf(path,sizeof path,"%s/%s.ppm",dir,name);FILE*f=fopen(path,"wb");assert(f);fprintf(f,"P6\n%d %d\n255\n",W,H);for(int y=0;y<H;y++)for(int x=0;x<W;x++){uint32_t p=storage[1+y*STRIDE+x];unsigned char b[3]={p>>16,p>>8,p};fwrite(b,1,3,f);}fclose(f);}
int main(int argc,char**argv){
 assert(argc==2);struct guest_theme t;struct su_pal saved=su_pal;scene();
 struct pin_ui_frame f={sizeof f,W,H,STRIDE,PIN_UI_FRAME_CLEAR,count,storage+1,items};
 uint64_t hashes[3];
 for(int mode=0;mode<3;mode++){
  seed();guest_theme_derive(mode==1?GUEST_THEME_LIGHT:GUEST_THEME_DARK,mode==2?0x1764c0:GUEST_ACCENT_DEFAULT,&t);
  assert(!native_ui_render_canvas(&f,&t));assert(!memcmp(&saved,&su_pal,sizeof saved));guards();
  assert(storage[1]==(t.color[GTC_BG]&0xffffff));hashes[mode]=hash();image(argv[1],mode==0?"dark":mode==1?"light":"blue");
 }
 assert(hashes[0]!=hashes[1]&&hashes[0]!=hashes[2]);
 // Optional clear leaves untouched pixels intact, including row padding.
 seed();count=0;add(PIN_UI_PANEL,0,20,20,100,100,"","",0);f.count=count;f.flags=0;
 assert(!native_ui_render_canvas(&f,0));assert(storage[1]==GUARD);guards();
 // Entirely off-canvas extreme coordinates cannot overflow; text arrays need no NUL.
 seed();count=0;add(PIN_UI_BUTTON,63,-20,-20,120,70,"","",UINT_MAX);
 memset(items[0].label,'X',sizeof items[0].label);memset(items[0].value,'Y',sizeof items[0].value);
 add(PIN_UI_ROW,0,INT_MIN,INT_MAX,W,H,"offscreen","",0);
 add(PIN_UI_PROGRESS,0,W-4,H-4,30,30,"clipped","",UINT_MAX);
 f.count=count;assert(!native_ui_render_canvas(&f,0));guards();
 for(int type=PIN_UI_TITLE;type<=PIN_UI_SEPARATOR;type++){
  seed();count=0;add(type,0,3,3,1,1,"tiny","value",1000);f.count=count;assert(!native_ui_render_canvas(&f,0));guards();
 }
 // Invalid whole frames reject before clear or palette changes.
 seed();f.flags=PIN_UI_FRAME_CLEAR;items[0].type=99;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);assert(storage[1]==GUARD);
 items[0].type=PIN_UI_LABEL;items[0].flags=64;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);items[0].flags=0;
 items[0].w=INT_MAX;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);items[0].w=1;
 f.stride=W-1;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.stride=STRIDE;
 f.count=65;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.count=1;
 f.flags=2;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.flags=0;
 f.items=0;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.count=0;assert(!native_ui_render_canvas(&f,0));
 assert(native_ui_render_canvas(0,0)==PIN_E_INVAL);assert(!memcmp(&saved,&su_pal,sizeof saved));guards();
 // Maximum item count and invalid canvas limits.
 f.items=items;f.count=64;f.flags=0;
 for(unsigned n=0;n<64;n++)items[n]=(struct pin_ui_item){.type=PIN_UI_SEPARATOR,.x=0,.y=(int)n,.w=1,.h=1};
 assert(!native_ui_render_canvas(&f,0));guards();
 f.width=PIN_UI_MAX_W+1;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.width=W;
 f.height=0;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.height=H;
 f.pixels=0;assert(native_ui_render_canvas(&f,0)==PIN_E_INVAL);f.pixels=storage+1;
 // Random production draws remain strictly inside item intersection and canvas.
 uint32_t small[64*71+2],rng=1234567;
 struct pin_ui_item item;
 struct pin_ui_frame tiny={sizeof tiny,64,64,71,0,1,small+1,&item};
 for(int trial=0;trial<6000;trial++){
  for(unsigned k=0;k<sizeof small/sizeof *small;k++)small[k]=GUARD;
  memset(&item,0,sizeof item);rng=rng*1664525+1013904223;
  item.type=1+rng%10;item.flags=(rng>>8)&63;item.amount=rng>>12;
  item.x=(trial%17==0)?INT_MIN:(int)((rng>>7)%192)-64;
  item.y=(trial%19==0)?INT_MAX:(int)((rng>>16)%192)-64;
  item.w=1+(rng%80);item.h=1+((rng>>20)%80);
  memset(item.label,'A'+trial%26,sizeof item.label);memset(item.value,'v',sizeof item.value);
  assert(!native_ui_render_canvas(&tiny,&t));
  assert(small[0]==GUARD&&small[64*71+1]==GUARD);
  for(int y=0;y<64;y++)for(int x=0;x<71;x++){
   int inside=x<64&&(int64_t)x>=item.x&&(int64_t)x<(int64_t)item.x+item.w&&
                    (int64_t)y>=item.y&&(int64_t)y<(int64_t)item.y+item.h;
   if(!inside)assert(small[1+y*71+x]==GUARD);
  }
  assert(!memcmp(&saved,&su_pal,sizeof saved));
 }
 puts("native renderer: all10 semantics, theme/accent, palette restore, clipped/unterminated/tiny controls, no-clear/padded stride and invalid frames and6000 clipped fuzz fixtures passed");
}
