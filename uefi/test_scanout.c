/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include <assert.h>
#include "scanout.h"
static _Alignas(16) unsigned fb[1080][1936];
static unsigned src[240][320],map[1920],row[1920];
static struct pc_damage damage;
int main(void){
    struct pc_scanout s;
    uintptr_t base=(uintptr_t)fb;
    assert(!scanout_setup(&s,base,sizeof fb-1,1936,1920,1080,0,0,1440,1080));
    assert(!scanout_setup(&s,base,sizeof fb,1936,1920,1080,481,0,1440,1080));
    assert(!scanout_setup(&s,base,sizeof fb,1936,1920,1080,0,1,1440,1080));
    assert(!scanout_setup(&s,base,sizeof fb,1936,1920,1080,1,0,1440,1080));
    assert(!scanout_setup(&s,base,sizeof fb,1916,1920,1080,0,0,1440,1080));
    for(unsigned y=0;y<240;y++)for(unsigned x=0;x<320;x++)src[y][x]=1+x+320*y;
    for(unsigned h=480;h<=1080;h+=120){
        unsigned w=h*4/3,left=(1920-w)/2,top=(1080-h)/2;
        assert(scanout_setup(&s,base,sizeof fb,1936,1920,1080,left,top,w,h));
        for(unsigned x=0;x<w;x++)map[x]=x*320/w;
        damage.valid=0;
        assert(scanout_damage(&damage,src[0],w)==w*240);
        scanout_cart(&s,w,h,src[0],map,row,&damage);
        assert(!scanout_damage(&damage,src[0],w));
        for(int y=0;y<240;y++)src[y][y*17%320]^=0x123456;
        assert(scanout_damage(&damage,src[0],w)<w*240);
        scanout_cart(&s,w,h,src[0],map,row,&damage);
        for(unsigned y=0;y<1080;y++)for(unsigned x=0;x<1936;x++){
            unsigned expected=x-left<w&&y-top<h?src[(y-top)*240/h][(x-left)*320/w]:0;
            assert(fb[y][x]==expected);
            fb[y][x]=0;
        }
    }
}
