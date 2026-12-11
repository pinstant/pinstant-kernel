/* Native semantic controls using the OS sysui fonts/palette/drawing kit.
 * Foreground-only: caller owns app canvas and validates all referenced memory.
 * GPL-2.0-or-later. */
#include "native_ui_render.h"
#include "pin_abi.h"
#include "sysui_draw.h"
#include "guest.h"
#include <string.h>

static int clamp(int n,int lo,int hi) { return n<lo?lo:n>hi?hi:n; }
static void text_copy(char *dst,const char *src,unsigned n) {
    for(unsigned i=0;i<n;i++) {
        unsigned c=(unsigned char)src[i];
        if(!c){dst[i]=0;return;}
        dst[i]=(c<32||c==127)?' ':(char)c;
    }
    dst[n]=0;
}
/* Clip to each semantic item's rectangle as well as the frame. Coordinates
 * outside the frame are accepted, but never reach arithmetic in sysui_draw. */
static int item_surface(const struct surf *frame,const struct pin_ui_item *i,
                        struct surf *s,int *x,int *y) {
    int64_t l=i->x,t=i->y,r=l+i->w,b=t+i->h;
    if(r<=0||b<=0||l>=frame->w||t>=frame->h)return 0;
    int left=l<0?0:(int)l,top=t<0?0:(int)t;
    int right=r>frame->w?frame->w:(int)r,bottom=b>frame->h?frame->h:(int)b;
    *s=(struct surf){frame->px+top*frame->stride+left,right-left,bottom-top,frame->stride};
    *x=i->x-left;*y=i->y-top;return 1;
}
static void line(struct surf *s,const struct sfont *font,int x,int y,int right,
                 const char *text,uint32_t color) {
    if(right<=x)return;
    su_text(s,font,x,y,text,color,right);
}
static void control(struct surf *s,int x,int y,int w,int h,int radius,int focused,
                    uint32_t fill,uint32_t outline) {
    su_rrect(s,x,y,w,h,radius,focused?su_pal.accent_hi:outline);
    int inset=focused?3:1;
    if(w>2*inset&&h>2*inset)
        su_rrect(s,x+inset,y+inset,w-2*inset,h-2*inset,clamp(radius-inset,0,24),fill);
}
int native_ui_render_canvas(const struct pin_ui_frame *f,const struct guest_theme *theme) {
    if(!f||f->size<sizeof *f||!f->pixels||!f->width||!f->height||
       f->width>PIN_UI_MAX_W||f->height>PIN_UI_MAX_H||f->stride<f->width||
       f->stride>PIN_UI_MAX_STRIDE||f->flags&~PIN_UI_FRAME_CLEAR||
       f->count>PIN_UI_MAX_ITEMS||(f->count&&!f->items))return PIN_E_INVAL;
    const uint32_t allowed=PIN_UI_F_FOCUSED|PIN_UI_F_PRIMARY|PIN_UI_F_DISABLED|
        PIN_UI_F_ON|PIN_UI_F_DANGER|PIN_UI_F_MUTED;
    /* Reject malformed frames before any pixel or global palette change. */
    for(unsigned n=0;n<f->count;n++) {
        const struct pin_ui_item *i=&f->items[n];
        if(i->type<PIN_UI_TITLE||i->type>PIN_UI_SEPARATOR||i->flags&~allowed||
           i->w<=0||i->h<=0||i->w>(int)PIN_UI_MAX_W||i->h>(int)PIN_UI_MAX_H)return PIN_E_INVAL;
    }
    struct su_pal saved=su_pal;
    su_pal_from_theme(theme);sysui_fonts_init();
    struct surf frame={f->pixels,(int)f->width,(int)f->height,(int)f->stride};
    if(f->flags&PIN_UI_FRAME_CLEAR)su_fill(&frame,0,0,frame.w,frame.h,su_pal.bg);
    int radius=theme?clamp((int)(theme->radius>24?24:theme->radius),4,24):16;
    for(unsigned n=0;n<f->count;n++) {
        const struct pin_ui_item *i=&f->items[n];struct surf s;int x,y;
        if(!item_surface(&frame,i,&s,&x,&y))continue;
        int w=i->w,h=i->h,right=x+w,pad=clamp(w/20,8,18);
        int disabled=(i->flags&PIN_UI_F_DISABLED)!=0;
        int focus=(i->flags&PIN_UI_F_FOCUSED)&&!disabled;
        int primary=(i->flags&PIN_UI_F_PRIMARY)!=0;
        int danger=(i->flags&PIN_UI_F_DANGER)!=0;
        uint32_t ink=(disabled||(i->flags&PIN_UI_F_MUTED))?su_pal.text_dim:su_pal.text;
        uint32_t accent=danger?su_pal.error:su_pal.accent;
        char label[97],value[161];text_copy(label,i->label,96);text_copy(value,i->value,160);
        switch(i->type) {
        case PIN_UI_PANEL:
            su_rrect(&s,x,y,w,h,radius,su_pal.surface);break;
        case PIN_UI_TITLE:
            line(&s,&sysui_f_title,x,y,right,label,ink);
            if(value[0]&&h>sysui_f_title.line)
                line(&s,&sysui_f_small,x,y+sysui_f_title.line+4,right,value,su_pal.text_dim);
            break;
        case PIN_UI_BUTTON: {
            uint32_t fill=disabled?su_pal.surface:primary?accent:focus?su_pal.raised:su_pal.surface;
            control(&s,x,y,w,h,radius,focus,fill,su_pal.line);
            uint32_t c=primary&&!disabled?(danger?(su_pal.light?0xffffff:0x17141c):su_pal.on_accent):danger&&!disabled?su_pal.error:ink;
            int tx=x+(w-su_text_w(&sysui_f_body,label))/2;if(tx<x+pad)tx=x+pad;
            line(&s,&sysui_f_body,tx,y+(h-sysui_f_body.line)/2,right-pad,label,c);break;
        }
        case PIN_UI_FIELD:
            control(&s,x,y,w,h,radius,focus,su_pal.well,su_pal.line);
            if(h>=64) {
                line(&s,&sysui_f_small,x+pad,y+7,right-pad,label,su_pal.text_dim);
                line(&s,&sysui_f_body,x+pad,y+7+sysui_f_small.line,right-pad,value,ink);
                break;
            }
            /* Compact fields use the same two-column layout as rows. */
            /* fall through */
        case PIN_UI_ROW: {
            if(i->type==PIN_UI_ROW)
                control(&s,x,y,w,h,radius,focus,focus?su_pal.raised:su_pal.surface,su_pal.surface);
            int mid=x+w*55/100;
            line(&s,&sysui_f_body,x+pad,y+(h-sysui_f_body.line)/2,value[0]?mid:right-pad,label,danger&&!disabled?su_pal.error:ink);
            if(value[0])line(&s,&sysui_f_small,mid+8,y+(h-sysui_f_small.line)/2,right-pad,value,disabled?su_pal.text_dim:su_pal.accent_hi);
            break;
        }
        case PIN_UI_TOGGLE: {
            control(&s,x,y,w,h,radius,focus,focus?su_pal.raised:su_pal.surface,su_pal.surface);
            int sw=w>=110?52:w/3,sh=h>=38?28:h-10;
            int sx=right-pad-sw,sy=y+(h-sh)/2;
            int on=(i->flags&PIN_UI_F_ON)!=0;
            line(&s,&sysui_f_body,x+pad,y+(h-sysui_f_body.line)/2,sx-12,label,ink);
            if(sw>8&&sh>4) {
                uint32_t track=on&&!disabled?accent:su_pal.line;
                su_rrect(&s,sx,sy,sw,sh,sh/2,track);
                int d=sh-6,kx=on?sx+sw-d-3:sx+3;
                su_rrect(&s,kx,sy+3,d,d,d/2,disabled?su_pal.text_dim:on?su_pal.on_accent:su_pal.text);
            }
            break;
        }
        case PIN_UI_LABEL:case PIN_UI_STATUS:
            line(&s,i->type==PIN_UI_LABEL?&sysui_f_body:&sysui_f_small,x,y,right,label,danger&&!disabled?su_pal.error:primary&&!disabled?su_pal.accent_hi:ink);
            if(value[0]&&h>=sysui_f_body.line+sysui_f_small.line)
                line(&s,&sysui_f_small,x,y+sysui_f_body.line,right,value,su_pal.text_dim);
            break;
        case PIN_UI_PROGRESS: {
            int bar=h>=42?y+h-10:y+(h-8)/2;
            if(h>=42)line(&s,&sysui_f_small,x,y,right,label,ink);
            su_rrect(&s,x,bar,w,8,4,su_pal.line);
            uint32_t amount=i->amount>1000?1000:i->amount;
            int filled=(int)((uint64_t)(unsigned)w*amount/1000);
            if(filled)su_rrect(&s,x,bar,filled,8,4,disabled?su_pal.text_dim:accent);
            break;
        }
        case PIN_UI_SEPARATOR:su_fill(&s,x,y+h/2,w,1,su_pal.line);break;
        }
    }
    su_pal=saved;return 0;
}
