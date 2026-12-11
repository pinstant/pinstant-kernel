// GPL-2.0-or-later. Real compositor and backing lifetime with a fake display.
#include <stddef.h>
#include "launch_cover.h"
#include "games.h"
#include "sysui_draw.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
static const void *front;
static uint64_t latch=1;
static unsigned releases,frees;
static int missing;
// Agent D: the resuming game's last frame (liveview.c), when it has one.
static uint32_t last_px[16];
static const void *last_frame;
static unsigned front_w,cover_asks;
int liveview_cover(const char *key,const void **px,unsigned *w,unsigned *h){
 assert(!strcmp(key,"test.game"));cover_asks++;
 if(!last_frame)return 0;
 *px=last_frame;*w=1920;*h=1080;return 1;
}
struct sfont sysui_f_title;
void sysui_fonts_init(void){}
int su_text(struct surf *s,const struct sfont *f,int x,int y,const char *text,uint32_t color,int max){(void)s;(void)f;(void)x;(void)y;(void)text;(void)color;(void)max;return 0;}
void st_log(const char *fmt,...){(void)fmt;}
void dcache_clean_range(const void *p,unsigned long n){assert(p&&n);}
void tracked_free(void *p){assert(!p||p!=front);if(p)frees++;free(p);}
void hvs_present_scaled(const void *p,unsigned w,unsigned h,unsigned pitch){assert(p&&((w==1280&&h==720)||p==last_frame)&&pitch==w*4);front=p;front_w=w;latch++;}
void hvs_release_app(void){front=(void *)0x1234;latch++;releases++;}
uint64_t hvs_last_latch_us(void){return latch;}
int games_find(const char *id){assert(!strcmp(id,"test.game"));return 0;}
int games_internal(int i,game_info_t *out,const char **entry,int *type,uint64_t *perms){(void)i;(void)entry;(void)type;(void)perms;memset(out,0,sizeof(*out));strcpy(out->title,"Test Game");return 0;}
game_image_t games_load_launch_art(const char *id,game_art_t kind){
 assert(!strcmp(id,"test.game"));if(missing)return (game_image_t){0};
 int w=kind==GAME_ART_LOGO?128:640,h=kind==GAME_ART_LOGO?32:360;
 uint32_t *p=malloc((size_t)w*h*4);assert(p);
 for(int i=0;i<w*h;i++)p[i]=kind==GAME_ART_LOGO?0x80ffffff:0xff204080;
 return (game_image_t){p,w,h};
}
int main(void){
 struct prog *a=(void *)1,*b=(void *)2;
 launch_cover_begin(a,"test.game");const uint32_t *image=front;
 assert(image[100*1280+100]!=image[700*1280+1200]); // wordmark and artwork both rendered
 unsigned before=frees;uint64_t old=latch;
 latch=0;launch_cover_presented(a,0);assert(frees==before);latch=old; // no first latch acknowledgement
 launch_cover_presented(b,old);assert(frees==before); // another app cannot release it
 launch_cover_presented(a,old);assert(frees==before); // no new latch: backing retained
 front=(void *)0x5678;latch++;launch_cover_presented(a,old);assert(frees==before); // static low-memory scanout is kernel-owned for boot lifetime
 for(int i=0;i<10;i++){launch_cover_begin(a,"test.game");launch_cover_abort(b);assert(front!=(void *)0x1234);launch_cover_abort(a);}
 assert(releases==10);
 missing=1;launch_cover_begin(a,"test.game");assert(front);launch_cover_abort(a);
 missing=0;
 // Resume without a last frame: the artwork, exactly as a fresh launch.
 launch_cover_resume(a,"test.game");assert(cover_asks==1&&front_w==1280&&launch_cover_pending(a));launch_cover_abort(a);
 // Resume with one: it is shown as it is (no artwork loaded, nothing freed), and handed over like any cover.
 last_frame=last_px;before=frees;
 launch_cover_resume(a,"test.game");assert(front==last_px&&front_w==1920&&frees==before&&launch_cover_pending(a)&&launch_cover_showing());
 launch_cover_resume(a,"test.game");assert(cover_asks==2); // already showing: not asked again
 launch_cover_begin(a,"test.game");assert(front==last_px); // the loader's later begin keeps it
 old=latch;launch_cover_presented(b,old-1);assert(launch_cover_pending(a)); // another program's frame
 launch_cover_presented(a,old);assert(launch_cover_pending(a)); // no new latch yet
 latch++;launch_cover_presented(a,old);assert(!launch_cover_pending(a)&&!launch_cover_showing());
 // A fresh launch never shows a last frame, even when one exists.
 launch_cover_begin(a,"test.game");assert(front!=last_px&&front_w==1280);launch_cover_abort(a);
 // A failed resume aborts through the same path.
 unsigned rel=releases;launch_cover_resume(a,"test.game");launch_cover_abort(a);assert(releases==rel+1&&!launch_cover_pending(a));
 puts("Launch cover PASS: art/alpha composition, first-frame latch, foreign owner, failure/cancel teardown, missing-art fallback and the last frame on resume");
}
