// GPL-2.0-or-later
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "surface.h"
#include "scene.h"
#include "hvs.h"
#include "guest.h"
#include "os_settings.h"

static uint32_t game[64*64], overlay[64*64];
static int panel, toast;
void hvs_screen_size(unsigned *w, unsigned *h) { *w=*h=64; }
int guest_blur_pct(const struct guest_theme *t) { (void)t; return 62; }
void sysui_prepare_frame(void) { panel++; }
void toast_prepare_frame(void) { toast++; }
int hvs_planes(struct hvs_plane *p, int max)
{
    assert(max>=3);
    p[0]=(struct hvs_plane){game,64,64,256,0,0,64,64,4095,-3,0};
    p[1]=(struct hvs_plane){overlay,64,64,256,0,0,64,64,4095,4,0};
    p[2]=(struct hvs_plane){overlay,64,64,256,0,0,64,64,4095,5,0};
    return 3;
}

int main(void)
{
    struct sg_pacer pace = {0};
    assert(sg_due(&pace,1000,1));
    assert(!sg_due(&pace,17666,0));    // one vblank
    assert(!sg_due(&pace,34333,1));    // new preview, defer
    assert(sg_due(&pace,51000,1));     // no starvation
    assert(sg_due(&pace,84333,0));     // two vblanks
    assert(sg_due(&pace,200000,1));    // stale, refresh immediately
    unsigned stride=0;
    struct sg_plane stack[] = {
        {game,64,64,256,0,0,64,64,4095,0},
        {overlay,16,16,256,16,16,16,16,4095,0}
    };
    assert(scene_opaque(stack,2,0,0,16,16,&stride)==game && stride==256);
    assert(scene_opaque(stack,2,17,17,15,15,&stride)==overlay+65);
    assert(!scene_opaque(stack,2,15,16,2,2,&stride));  // partial overlap
    stack[1].argb=1;
    assert(!scene_opaque(stack,2,16,16,2,2,&stride));
    stack[1].argb=0; stack[1].alpha12=1200;
    assert(!scene_opaque(stack,2,16,16,2,2,&stride));
    stack[1].alpha12=4095; stack[1].dw=32;
    assert(!scene_opaque(stack,2,16,16,2,2,&stride));
    assert(!scene_opaque(stack,1,63,0,2,2,&stride));
    assert(!scene_opaque(stack,1,-1,0,2,2,&stride));
    uint32_t out[4096], tmp[4096];
    struct app_plane_hw p[2] = {{.addr=(uintptr_t)game,.sw=64,.sh=64,.dw=64,.dh=64,.pitch=256,.a12=4095}};
    for (int i=0; i<4096; ++i) game[i]=i&1 ? 0xff0000 : 0x0000ff;
    assert(!surface_resolve(out,64,64,64,64,p,1));
    assert(out[0]==0xffff0000 && out[1]==0xff0000ff);
    for (int side=8; side<=32; side*=2) {
        assert(!surface_resolve(out,side,side,64,64,p,1));
        for (int i=0; i<side*side; ++i) assert(out[i]==0xff800080);
    }
    // Check the 4:3 area reduction used by a 720p game in the 960px hero.
    // Every output sample has two contributing source columns.
    assert(!surface_resolve(out,48,48,64,64,p,1));
    assert(out[0]==0xffbf0040 && out[1]==0xff800080 && out[2]==0xff4000bf);
    // The scalar per-pixel alpha path is an independent reference when
    // all alpha bytes are 255. Exercise growth and reduction, odd widths,
    // padded rows and half-way channel values.
    for (int i=0; i<4096; ++i) game[i]=0xff000000 | ((i*3179123u)&0xffffff);
    for (unsigned sw=29; sw<=64; sw+=7) {
        p[0].sw=sw;
        for (unsigned w=17; w<=64; ++w) {
            p[0].argb=0;
            assert(!surface_resolve(out,w,48,64,64,p,1));
            p[0].argb=1;
            assert(!surface_resolve(tmp,w,48,64,64,p,1));
            // Rounding can differ by one level on each filter axis.
            for (unsigned i=0; i<w*48; ++i) {
                assert((out[i]>>24)==(tmp[i]>>24));
                for (unsigned shift=0; shift<24; shift+=8) {
                    int delta=(int)((out[i]>>shift)&255)-(int)((tmp[i]>>shift)&255);
                    assert(delta>=-2 && delta<=2);
                }
            }
        }
    }
    p[0].argb=0; p[0].sw=64;
    for (int i=0; i<4096; ++i) game[i]=i&1 ? 0xff0000 : 0x0000ff;
    p[1]=p[0]; p[1].addr=(uintptr_t)overlay; p[1].argb=1;
    for (int i=0; i<4096; ++i) overlay[i]=0x8000ff00;
    assert(!surface_resolve(out,64,64,64,64,p,2));
    assert(out[0]==0xff7f8000 && out[1]==0xff00807f);
    p[0].dw=32; p[0].x=16;
    assert(!surface_resolve(out,53,37,64,64,p,1));
    assert(out[0]==0xff000000 && out[26]!=0xff000000 && out[52]==0xff000000);
    p[0].x=33;
    assert(surface_resolve(out,53,37,64,64,p,1)<0);
    assert(surface_resolve(out,65,64,64,64,p,1)<0);
    assert(surface_resolve(out,64,64,64,64,p,0)<0);
    struct sg_plane sp[SCENE_MAX];
    assert(scene_below(SCENE_CARD,sp)==1);
    sg_sample(sp,1,0,0,64,64,out);
    assert(out[0]==0x800080);
    // Non-integral, padded scanout. Force the reference path using a
    // fully transparent second layer and compare every downsampled block.
    for (int i=0; i<4096; ++i) game[i]=i*0x010505u;
    memset(overlay,0,sizeof overlay);
    sp[0].sw=43; sp[0].sh=43;
    sp[1]=sp[0]; sp[1].buf=overlay; sp[1].argb=1;
    sg_sample(sp,1,8,0,56,64,out);
    sg_sample(sp,2,8,0,56,64,tmp);
    assert(!memcmp(out,tmp,7*8*4));
    struct guest_theme th={.flags=GUEST_THEME_GLASS,.glass_dim=75};
    scene_card(&th,0,0,48,32,out);
    memset(overlay,0,sizeof overlay);
    scene_card(&th,0,0,48,32,tmp);
    assert(!memcmp(tmp,out,48*32*4)); // the toast never samples itself
    memset(game,0,sizeof game);
    scene_card(&th,0,0,48,32,tmp);
    assert(memcmp(tmp,out,48*32*4));
    scene_card(&th,60,0,48,32,out); // sliding offscreen
    scene_prepare();
    assert(panel==1 && toast==1);
    struct os_settings s;
    os_settings_defaults(&s,0);
    assert(!s.game_beside);
    char json[2048];
    s.game_beside=1;
    assert(os_settings_format(&s,json,sizeof json)>0);
    os_settings_defaults(&s,0);
    assert(!os_settings_parse(json,strlen(json),&s) && s.game_beside);
    puts("PASS compositor: RGB, layers, filtering, glass, clipping, settings");
}
