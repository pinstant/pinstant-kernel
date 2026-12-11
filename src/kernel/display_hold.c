#include "display_hold.h"
#include <string.h>

void display_hold_rgb(void *dst, unsigned w, unsigned h, unsigned stride,
                      const struct hvs_plane *planes, unsigned count)
{
    if (!dst || !w || !h || w > stride / 4) return;
    for (unsigned y = 0; y < h; ++y) {
        uint32_t *row = (uint32_t *)((uint8_t *)dst + (size_t)y * stride);
        for (unsigned x = 0; x < w; ++x) row[x] = 0xff17151d;
    }
    for (unsigned i = 0; i < count; ++i) {
        const struct hvs_plane *p = planes+i;
        if (!p->buf || !p->sw || !p->sh || !p->dw || !p->dh || p->sw > p->pitch/4) continue;
        int64_t x0=p->x<0?0:p->x, y0=p->y<0?0:p->y;
        int64_t x1=(int64_t)p->x+p->dw, y1=(int64_t)p->y+p->dh;
        if (x1>w) x1=w;
        if (y1>h) y1=h;
        if (x0>=x1 || y0>=y1) continue;
        unsigned alpha=p->alpha12>4095?4095:p->alpha12;
        if (!alpha) continue;
        for (int64_t y=y0; y<y1; ++y) {
            unsigned sy=(unsigned)((uint64_t)(y-p->y)*p->sh/p->dh);
            const uint32_t *src=(const uint32_t *)((const uint8_t *)p->buf+(size_t)sy*p->pitch);
            uint32_t *row=(uint32_t *)((uint8_t *)dst+(size_t)y*stride);
            if (!p->argb && alpha==4095 && p->sw==p->dw) {
                memcpy(row+x0, src+x0-p->x, (size_t)(x1-x0)*4);
                continue;
            }
            for (int64_t x=x0; x<x1; ++x) {
                uint32_t s=src[(uint64_t)(x-p->x)*p->sw/p->dw];
                if (!p->argb && alpha==4095) { row[x]=s; continue; }
                unsigned a=p->argb?(s>>24)*alpha/4095:255*alpha/4095;
                uint32_t d=row[x], out=0xff000000;
                for (int sh=0; sh<24; sh+=8)
                    out|=((((s>>sh)&255)*a+((d>>sh)&255)*(255-a))/255)<<sh;
                row[x]=out;
            }
        }
    }
}
