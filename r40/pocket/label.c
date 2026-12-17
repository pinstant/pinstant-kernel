#include "pocket.h"
#include "recovery_font.h"
void label(int cx,int y,const char *s,unsigned color,int large){
    const rf_face_t *f=large?&RF_LABEL:&RF_CAPTION;
    int w=0;
    for(const char *p=s;*p;p++)w+=f->g[*p-32].adv;
    int x=cx-w/2;
    for(;*s;s++){
        const rf_glyph_t *g=&f->g[*s-32];
        logo_blit_mask(x+g->ox,y+g->oy,g->w,g->h,f->px+g->off,color,1000);
        x+=g->adv;
    }
}
