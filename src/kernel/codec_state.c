// Only declared pointer fields become relocation records. Audio samples and
// scalar words are never searched for pointer-looking values.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "codec_state.h"
#include <stdlib.h>
#include <string.h>
#define ALLOC_MAGIC UINT64_C(0x50494e434f444543)
struct __attribute__((aligned(16))) codec_alloc_header { uint64_t magic, bytes; void *allocation; uint64_t pad; };
void *pin_codec_alloc(size_t n)
{
    if (!n || n > SIZE_MAX - sizeof(struct codec_alloc_header) - 63) return 0;
    void *raw = malloc(sizeof(struct codec_alloc_header) + n + 63);
    if (!raw) return 0;
    uintptr_t aligned=((uintptr_t)raw+sizeof(struct codec_alloc_header)+63)&~(uintptr_t)63;
    struct codec_alloc_header *h=(struct codec_alloc_header *)aligned-1;
    h->magic = ALLOC_MAGIC; h->bytes = n; h->allocation=raw; h->pad=0; return h + 1;
}
size_t pin_codec_size(const void *p)
{
    if (!p) return 0;
    const struct codec_alloc_header *h = (const struct codec_alloc_header *)p - 1;
    return h->magic == ALLOC_MAGIC ? (size_t)h->bytes : 0;
}
void pin_codec_free(void *p)
{
    if (!p) return;
    struct codec_alloc_header *h = (struct codec_alloc_header *)p - 1;
    if (h->magic != ALLOC_MAGIC) return;
    void *raw=h->allocation; h->magic = 0; free(raw);
}
void *pin_codec_calloc(size_t n, size_t size)
{
    if (size && n > SIZE_MAX / size) return 0;
    void *p = pin_codec_alloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
void *pin_codec_realloc(void *p, size_t n)
{
    if (!p) return pin_codec_alloc(n);
    if (!n) { pin_codec_free(p); return 0; }
    size_t old = pin_codec_size(p);
    if (!old) return 0;
    void *q = pin_codec_alloc(n);
    if (q) { memcpy(q, p, old < n ? old : n); pin_codec_free(p); }
    return q;
}
#define GRAPH_NODES 4096u
#define GRAPH_REFS 32768u
#define GRAPH_BYTES (32u << 20) // serialized decoder work bound, never an owner audio quota
struct graph_node { void *data; uint32_t bytes, type, seen, external; };
struct graph_ref { uint32_t from, offset, to, target, seen; };
struct codec_graph {
    struct graph_node *nodes; struct graph_ref *refs;
    unsigned nn, nc, nr, rc;
    uint64_t bytes;
    int error, loaded, owns;
};
struct codec_graph *codec_graph_new(void) { return calloc(1, sizeof(struct codec_graph)); }
void codec_graph_fail(struct codec_graph *g) { if (g) g->error = 1; }
void codec_graph_mark(struct codec_graph *g, unsigned node) { if (g && node < g->nn) g->nodes[node].seen=1; else codec_graph_fail(g); }
void codec_graph_delete(struct codec_graph *g)
{
    if (!g) return;
    if (g->owns) for (unsigned k = 0; k < g->nn; k++) if (!g->nodes[k].external) pin_codec_free(g->nodes[k].data);
    free(g->nodes); free(g->refs); free(g);
}
void codec_graph_release(struct codec_graph *g) { if (g) g->owns = 0; codec_graph_delete(g); }
static int reserve(void **p, unsigned *cap, unsigned n, unsigned max, size_t item)
{
    if (n > max) return -1;
    if (n <= *cap) return 0;
    unsigned c = *cap ? *cap * 2 : 16;
    if (c < n) c = n;
    if (c > max) c = max;
    void *q = realloc(*p, (size_t)c * item);
    if (!q) return -1;
    *p = q; *cap = c; return 0;
}
int codec_graph_add(struct codec_graph *g, void *p, uint32_t bytes, uint32_t type)
{
    if (!g || g->error || !p || !bytes || !type || bytes > GRAPH_BYTES) { codec_graph_fail(g); return -1; }
    for (unsigned k = 0; k < g->nn; k++) if (g->nodes[k].data == p) {
        if (g->nodes[k].bytes != bytes || g->nodes[k].type != type) g->error = 1;
        return g->error ? -1 : (int)k;
    }
    if (g->loaded || g->bytes + bytes > GRAPH_BYTES || reserve((void **)&g->nodes, &g->nc, g->nn + 1, GRAPH_NODES, sizeof *g->nodes)) { g->error = 1; return -1; }
    unsigned k = g->nn++;
    g->nodes[k] = (struct graph_node){p, bytes, type, k == 0, 0}; g->bytes += bytes;
    return (int)k;
}
static int locate(struct codec_graph *g, const void *p, uint32_t span, uint32_t *offset)
{
    uintptr_t a = (uintptr_t)p;
    for (unsigned k = 0; k < g->nn; k++) {
        uintptr_t b = (uintptr_t)g->nodes[k].data;
        if (a >= b && a - b <= g->nodes[k].bytes && span <= g->nodes[k].bytes - (a - b)) {
            *offset = (uint32_t)(a - b); return (int)k;
        }
    }
    return -1;
}
static int link_field(struct codec_graph *g, void *field, unsigned to, uint32_t target)
{
    uint32_t off;
    int from = locate(g, field, sizeof(void *), &off);
    if (from < 0 || off % sizeof(void *) || to >= g->nn || target > g->nodes[to].bytes) { g->error = 1; return -1; }
    g->nodes[to].seen = 1;
    if (g->loaded) {
        for (unsigned k = 0; k < g->nr; k++) if (g->refs[k].from == (unsigned)from && g->refs[k].offset == off) {
            struct graph_ref *r = &g->refs[k];
            if (r->to != to || r->target != target || r->seen) { g->error = 1; return -1; }
            r->seen = 1; return 0;
        }
        g->error = 1; return -1;
    }
    if (reserve((void **)&g->refs, &g->rc, g->nr + 1, GRAPH_REFS, sizeof *g->refs)) { g->error = 1; return -1; }
    g->refs[g->nr++] = (struct graph_ref){(uint32_t)from,off,to,target,1}; return 0;
}
int codec_graph_follow(struct codec_graph *g, void *field, uint32_t type, uint32_t minimum)
{
    if (!g || g->error) return -1;
    void *p; memcpy(&p, field, sizeof p);
    if (!p) return -1;
    int k = -1;
    if (g->loaded) {
        for (unsigned n = 0; n < g->nn; n++) if (g->nodes[n].data == p) { k = (int)n; break; }
    } else {
        size_t n = pin_codec_size(p);
        if (n <= UINT32_MAX) k = codec_graph_add(g, p, (uint32_t)n, type);
    }
    if (k < 0 || g->nodes[k].type != type || g->nodes[k].bytes < minimum) { g->error = 1; return -1; }
    if (link_field(g, field, (unsigned)k, 0)) return -1;
    return k;
}
int codec_graph_rebase(struct codec_graph *g, void *field, unsigned target, uint32_t span)
{
    if (!g || g->error || target >= g->nn) { codec_graph_fail(g); return -1; }
    void *p; memcpy(&p, field, sizeof p);
    if (!p) return 0;
    uint32_t off = 0;
    int k = locate(g, p, span, &off);
    if (k != (int)target) { g->error = 1; return -1; }
    return link_field(g, field, target, off);
}
int codec_graph_bind_external(struct codec_graph *g, unsigned node, void *data, uint32_t bytes)
{
    if (!g || !g->loaded || node >= g->nn || !data || bytes != g->nodes[node].bytes || g->nodes[node].external) {codec_graph_fail(g);return -1;}
    void *old=g->nodes[node].data;
    memcpy(data,old,bytes); g->nodes[node].data=data; g->nodes[node].external=1; g->nodes[node].seen=1;
    for (unsigned k=0;k<g->nr;k++) if (g->refs[k].from==node || g->refs[k].to==node) {
        struct graph_ref *r=&g->refs[k];
        void *p=(uint8_t *)g->nodes[r->to].data+r->target;
        memcpy((uint8_t *)g->nodes[r->from].data+r->offset,&p,sizeof p);
    }
    pin_codec_free(old); return 0;
}
void *codec_graph_data(struct codec_graph *g, unsigned node, uint32_t minimum)
{
    if (!g || node >= g->nn || g->nodes[node].bytes < minimum) { codec_graph_fail(g); return 0; }
    return g->nodes[node].data;
}
uint32_t codec_graph_type(struct codec_graph *g, unsigned n) { return g && n < g->nn ? g->nodes[n].type : 0; }
uint32_t codec_graph_size(struct codec_graph *g, unsigned n) { return g && n < g->nn ? g->nodes[n].bytes : 0; }
unsigned codec_graph_count(struct codec_graph *g) { return g ? g->nn : 0; }
int codec_graph_check(struct codec_graph *g)
{
    if (!g || g->error || !g->nn) return -1;
    for (unsigned k = 0; k < g->nn; k++) if (!g->nodes[k].seen) return -1;
    for (unsigned k = 0; k < g->nr; k++) if (!g->refs[k].seen) return -1;
    return 0;
}
int codec_graph_save(struct codec_graph *g, int (*put)(const void *, uint64_t))
{
    if (codec_graph_check(g)) return -1;
    uint32_t h[4] = {0x43534731u,g->nn,g->nr,(uint32_t)g->bytes};
    if (put(h, sizeof h)) return -1;
    for (unsigned k = 0; k < g->nn; k++) {
        uint32_t d[2] = {g->nodes[k].bytes,g->nodes[k].type};
        if (put(d,sizeof d) || put(g->nodes[k].data,g->nodes[k].bytes)) return -1;
    }
    for (unsigned k = 0; k < g->nr; k++) if (put(&g->refs[k],16)) return -1;
    return 0;
}
static int ref_cmp(const void *aa, const void *bb)
{
    const struct graph_ref *a=aa,*b=bb;
    if (a->from != b->from) return a->from < b->from ? -1 : 1;
    return a->offset < b->offset ? -1 : a->offset != b->offset;
}
struct codec_graph *codec_graph_load(int (*get)(void *, uint64_t))
{
    uint32_t h[4];
    if (get(h,sizeof h) || h[0]!=0x43534731u || !h[1] || h[1]>GRAPH_NODES || h[2]>GRAPH_REFS || h[3]>GRAPH_BYTES) return 0;
    struct codec_graph *g=codec_graph_new();
    if (!g) return 0;
    g->owns=1;
    for (unsigned k=0;k<h[1];k++) {
        uint32_t d[2];
        if (get(d,sizeof d) || !d[0] || d[0]>GRAPH_BYTES || g->bytes+d[0]>h[3] || !d[1]) goto bad;
        void *p=pin_codec_alloc(d[0]);
        if (!p) goto bad;
        if (codec_graph_add(g,p,d[0],d[1])<0) {pin_codec_free(p);goto bad;}
        if (get(p,d[0])) goto bad;
    }
    if (g->bytes!=h[3] || reserve((void **)&g->refs,&g->rc,h[2],GRAPH_REFS,sizeof *g->refs)) goto bad;
    for (unsigned k=0;k<h[2];k++) {
        struct graph_ref *r=&g->refs[k];
        memset(r,0,sizeof *r);
        if (get(r,16) || r->from>=g->nn || r->to>=g->nn || g->nodes[r->from].bytes<sizeof(void *) ||
            r->offset>g->nodes[r->from].bytes-sizeof(void *) || r->offset%sizeof(void *) || r->target>g->nodes[r->to].bytes) goto bad;
        g->nr++;
    }
    if (g->nr>1) qsort(g->refs,g->nr,sizeof *g->refs,ref_cmp);
    for (unsigned k=0;k<g->nr;k++) {
        struct graph_ref *r=&g->refs[k];
        if (k && !ref_cmp(r,&g->refs[k-1])) goto bad;
        void *p=(uint8_t *)g->nodes[r->to].data+r->target;
        memcpy((uint8_t *)g->nodes[r->from].data+r->offset,&p,sizeof p);
    }
    g->loaded=1; return g;
bad:
    codec_graph_delete(g); return 0;
}
