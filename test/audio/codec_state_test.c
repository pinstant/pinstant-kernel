// Typed graph relocation, corruption/truncation and opaque PCM preservation.
#include "../../src/kernel/codec_state.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
struct node { struct node *next; uintptr_t pcm_word; unsigned value; };
static unsigned char saved[4096]; static size_t written, cursor, limit;
static int put(const void *p,uint64_t n){if(n>sizeof saved-written)return -1;memcpy(saved+written,p,(size_t)n);written+=(size_t)n;return 0;}
static int get(void *p,uint64_t n){if(n>limit-cursor)return -1;memcpy(p,saved+cursor,(size_t)n);cursor+=(size_t)n;return 0;}
static int walk(struct codec_graph *g)
{
    for(unsigned k=0;k<codec_graph_count(g);k++) {
        struct node *n=codec_graph_data(g,k,sizeof *n);
        if(!n||codec_graph_type(g,k)!=1)return -1;
        codec_graph_follow(g,&n->next,1,sizeof *n);
    }
    return codec_graph_check(g);
}
int main(void)
{
    struct node *a=pin_codec_calloc(1,sizeof *a),*b=pin_codec_calloc(1,sizeof *b);
    assert(a&&b&&pin_codec_size(a)==sizeof *a);
    a->next=b;b->next=a;a->value=7;b->value=19;a->pcm_word=(uintptr_t)b;
    struct codec_graph *g=codec_graph_new();assert(g);
    assert(codec_graph_add(g,a,sizeof *a,1)==0&&!walk(g));
    assert(!codec_graph_save(g,put));codec_graph_delete(g);
    limit=written;g=codec_graph_load(get);assert(g&&!walk(g));
    struct node *copy=codec_graph_data(g,0,sizeof *copy),*other=copy->next;
    assert(copy!=a&&other!=b&&other->next==copy&&copy->value==7&&other->value==19);
    assert(copy->pcm_word==(uintptr_t)b); // opaque data is deliberately not pointer-scanned
    codec_graph_release(g);assert(pin_codec_size(copy)==sizeof *copy);
    pin_codec_free(other);pin_codec_free(copy);
    for(size_t cut=0;cut<written;cut++){cursor=0;limit=cut;g=codec_graph_load(get);assert(!g);}
    unsigned char original[sizeof saved];memcpy(original,saved,written);
    // A relocation aimed at a scalar stays unvisited by the declared schema.
    size_t refs=16+2*(8+sizeof *a);uint32_t scalar_offset=(uint32_t)offsetof(struct node,pcm_word);
    memcpy(saved+refs+4,&scalar_offset,4);cursor=0;limit=written;
    g=codec_graph_load(get);assert(g&&walk(g));codec_graph_delete(g);
    memcpy(saved,original,written);uint32_t invalid=0xffffffffu;
    memcpy(saved+refs+4,&invalid,4);cursor=0;g=codec_graph_load(get);assert(!g);
    memcpy(saved,original,written);memcpy(saved+refs+16,saved+refs,16);cursor=0;g=codec_graph_load(get);assert(!g);
    pin_codec_free(a);pin_codec_free(b);
    assert(!pin_codec_alloc(SIZE_MAX)&&!pin_codec_calloc(SIZE_MAX,2));
    puts("codec graph: typed cycles, exact relocation, opaque PCM, transfer, truncation and corrupt references passed");
    return 0;
}
