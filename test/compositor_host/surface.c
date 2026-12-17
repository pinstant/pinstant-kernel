// Resolve linear RGB planes for a shader consumer. GPL-2.0-or-later.
// One scanline of scratch, no intermediate screen image. Area filter on
// reduction, centre-aligned linear or requested pixel-art sampling on growth.
#include "surface.h"
#include "rgb_filter.h"
#include <string.h>

struct span { unsigned start, end; };
#define MAX_WIDTH 1920
static struct span columns[MAX_WIDTH];
static uint32_t row[MAX_WIDTH][4];
static uint32_t scan[4096] __attribute__((aligned(64)));

static struct span footprint(unsigned i, unsigned src, unsigned dst, int nearest)
{
    if (src > dst)
        return (struct span){ i * src * 256u / dst, (i+1) * src * 256u / dst };
    unsigned centre = (2*i+1)*src*128u/dst;
    unsigned x = nearest ? centre & ~255u : centre < 128 ? 0 : centre - 128;
    if (x > (src-1)*256u) x = (src-1)*256u;
    return (struct span){ x, x + 256 };
}

static inline uint32_t rgba(uint32_t c)
{
    return 0xff000000u | (c & 0xff00u) | ((c >> 16) & 255) | ((c & 255) << 16);
}

// An opaque layer whose filter fits two adjacent samples per axis.
// Cache both filtered scanlines and reuse shared rows across footprints.
// Weights use the same Q8 phase as the logical-to-source coordinate map.
struct pair { uint16_t first, second, weight; };
static int taps(struct pair *out, unsigned src, unsigned dst, int nearest)
{
    for (unsigned i=0; i<dst; ++i) {
        struct span span=footprint(i,src,dst,nearest);
        unsigned lo=span.start>>8, hi=(span.end-1)>>8;
        if (hi>lo+1) return 0;
        unsigned d=span.end-span.start;
        unsigned right=hi==lo ? 0 : span.end-(hi<<8);
        out[i]=(struct pair){lo,hi,(right*256+d/2)/d};
    }
    return 1;
}

static inline uint32_t mix_rgb(uint32_t a, uint32_t b, uint32_t k)
{
    // Eight fractional bits let red and blue share a multiply. The
    // weighted sums, including rounding, fit their 16-bit lanes.
    uint32_t rb = (a&0xff00ff)*(256-k) + (b&0xff00ff)*k + 0x800080;
    uint32_t g = (a&0xff00)*(256-k) + (b&0xff00)*k + 0x8000;
    return ((rb>>8)&0xff00ff) | ((g>>8)&0xff00);
}

static int opaque_pair(uint32_t *dst, unsigned stride, unsigned w, unsigned h, const struct app_plane_hw *p)
{
    static struct pair xs[MAX_WIDTH], ys[1080];
    static uint32_t lines[2][MAX_WIDTH];
    if (!taps(xs,p->sw,w,p->nearest) || !taps(ys,p->sh,h,p->nearest)) return 0;
    unsigned seen[2]={~0u,~0u};
    for (unsigned y=0; y<h; ++y, dst+=stride) {
        struct pair v=ys[y];
        for (unsigned j=v.first; j<=v.second; ++j) {
            if (seen[j&1]==j) continue;
            seen[j&1]=j;
            const uint8_t *src=(const uint8_t *)(uintptr_t)p->addr;
            rgb_read_row(scan,(const uint32_t *)(src+j*p->pitch),p->sw);
            uint32_t *out=lines[j&1];
            for (unsigned i=0; i<w; ++i) {
                struct pair u=xs[i];
                out[i]=mix_rgb(scan[u.first],scan[u.second],u.weight);
            }
        }
        const uint32_t *a=lines[v.first&1], *b=lines[v.second&1];
        for (unsigned i=0; i<w; ++i) dst[i]=rgba(mix_rgb(a[i],b[i],v.weight));
    }
    return 1;
}

static void layer(uint32_t *dst, unsigned stride, unsigned w, unsigned h, const struct app_plane_hw *p)
{
    const unsigned char *src = (const unsigned char *)(uintptr_t)p->addr;
    if (p->sw == w && p->sh == h && !p->argb && p->a12 == 4095) {
        for (unsigned y = 0; y < h; ++y) {
            const uint32_t *s = (const uint32_t *)(src + y*p->pitch);
            rgb_read_row(scan, s, w);
            for (unsigned x = 0; x < w; ++x) dst[x] = rgba(scan[x]);
            dst += stride;
        }
        return;
    }
    if (!p->argb && p->a12 == 4095 && (p->sw == 2*w || p->sw == 4*w || p->sw == 8*w) &&
        p->sh == h*(p->sw/w)) {
        unsigned side = p->sw/w;
        for (unsigned y=0; y<h; ++y, dst+=stride) {
            const uint32_t *s = (const uint32_t *)(src + y*side*p->pitch);
            for (unsigned x=0; x<w; ++x) dst[x] = rgba(rgb_box(s + x*side, p->pitch, side));
        }
        return;
    }
    if (!p->argb && p->a12==4095 && opaque_pair(dst,stride,w,h,p)) return;
    for (unsigned x = 0; x < w; ++x) columns[x] = footprint(x, p->sw, w, p->nearest);
    unsigned cached = ~0u;
    for (unsigned y = 0; y < h; ++y, dst += stride) {
        struct span sy = footprint(y, p->sh, h, p->nearest);
        memset(row, 0, w*sizeof row[0]);
        for (unsigned j = sy.start, next; j < sy.end; j = next) {
            next = (j | 255u) + 1;
            if (next > sy.end) next = sy.end;
            if (cached != (j>>8)) {
                cached = j>>8;
                rgb_read_row(scan, (const uint32_t *)(src + cached*p->pitch), p->sw);
            }
            const uint32_t *s = scan;
            for (unsigned x = 0; x < w; ++x) {
                struct span sx = columns[x];
                unsigned r=0, g=0, b=0, a=0;
                for (unsigned i = sx.start, k; i < sx.end; i = k) {
                    k = (i | 255u) + 1;
                    if (k > sx.end) k = sx.end;
                    uint32_t c = s[i>>8];
                    unsigned alpha = p->argb ? c>>24 : 255;
                    unsigned weight = k-i;
                    // Filter premultiplied colour so transparent pixels cannot bleed.
                    r += (((c>>16)&255)*alpha+127)/255 * weight;
                    g += (((c>>8)&255)*alpha+127)/255 * weight;
                    b += ((c&255)*alpha+127)/255 * weight;
                    a += alpha * weight;
                }
                unsigned d = sx.end-sx.start;
                row[x][0] += ((r+d/2)/d)*(next-j);
                row[x][1] += ((g+d/2)/d)*(next-j);
                row[x][2] += ((b+d/2)/d)*(next-j);
                row[x][3] += ((a+d/2)/d)*(next-j);
            }
        }
        unsigned dy = sy.end-sy.start;
        for (unsigned x = 0; x < w; ++x) {
            unsigned a = ((row[x][3]+dy/2)/dy*p->a12+2047)/4095;
            unsigned c = 0xff000000;
            for (unsigned i = 0; i < 3; ++i) {
                unsigned v = ((row[x][i]+dy/2)/dy*p->a12+2047)/4095;
                if (a != 255) v += (((dst[x]>>(8*i))&255)*(255-a)+127)/255;
                c |= v << (8*i);
            }
            dst[x] = c;
        }
    }
}

int surface_resolve(uint32_t *dst, unsigned w, unsigned h, unsigned sw, unsigned sh,
                    const struct app_plane_hw *pl, int n)
{
    if (!dst || !w || !h || w>sw || h>sh || sw>MAX_WIDTH || sh>1080 || !pl || n<=0 || n>APP_PLANES_MAX) return -1;
    for (int i=0; i<n; ++i) {
        const struct app_plane_hw *p = &pl[i];
        if (!p->addr || !p->sw || !p->sh || p->sw>4096 || p->sh>4096 || p->pitch<p->sw*4 ||
            p->x<0 || p->y<0 || p->dw>sw || p->dh>sh || p->x+p->dw>sw || p->y+p->dh>sh || p->a12>4095) return -1;
    }
    if (pl->dw!=sw || pl->dh!=sh || pl->argb || pl->a12!=4095)
        for (unsigned i=0; i<w*h; ++i) dst[i]=0xff000000;
    for (int i=0; i<n; ++i) {
        const struct app_plane_hw *p = &pl[i];
        unsigned x=(p->x*w+sw/2)/sw, x1=((p->x+p->dw)*w+sw/2)/sw;
        unsigned y=(p->y*h+sh/2)/sh, y1=((p->y+p->dh)*h+sh/2)/sh;
        if (x1>x && y1>y) layer(dst+y*w+x, w, x1-x, y1-y, p);
    }
    return 0;
}
