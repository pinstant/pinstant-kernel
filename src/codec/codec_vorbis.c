// codec_vorbis.c - stb_vorbis 1.25 (nothings/stb, public domain / MIT,
// unchanged) for encoded audio streams (src/kernel/audenc.c): the pushdata
// API only, memory from a buffer the caller gives (no malloc, no alloca in
// practice). Its own unit: its names clash with minimp3's. Agent H.
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PULLDATA_API
#define alloca(n) __builtin_alloca(n)
#include <math.h>
// The kernel's libc has no ldexp (stb_vorbis uses it for the float32 unpack).
static double pin_ldexp(double x, int e)
{
    while (e > 1000) { x *= 0x1p1000; e -= 1000; }
    while (e < -1000) { x *= 0x1p-1000; e += 1000; }
    union { double d; unsigned long long u; } m = { 0 };
    m.u = (unsigned long long)(e + 1023) << 52;
    return x * m.d;
}
#define ldexp pin_ldexp
#include "stb_vorbis.c"
#include "codec_vorbis_state.h"

// Use the actual private upstream types above, and enumerate every pointer.
// The arena itself is copied verbatim; only these declared fields relocate.
int codec_vorbis_graph_walk(struct codec_graph *g,uint32_t decoder_offset)
{
    unsigned bytes=codec_graph_size(g,0);
    if(codec_graph_count(g)!=2||codec_graph_type(g,0)!=VORBIS_ARENA_NODE||codec_graph_type(g,1)!=VORBIS_INPUT_NODE||
       bytes<sizeof(stb_vorbis)||decoder_offset>bytes-sizeof(stb_vorbis))return -1;
    char *arena=codec_graph_data(g,0,bytes);
    stb_vorbis *f=(stb_vorbis *)(arena+decoder_offset);
    if(f->channels<1||f->channels>STB_VORBIS_MAX_CHANNELS||f->codebook_count<1||f->codebook_count>256||
       f->floor_count<1||f->floor_count>64||f->residue_count<1||f->residue_count>64||
       f->mapping_count<1||f->mapping_count>64||f->alloc.alloc_buffer_length_in_bytes!=(int)bytes)return -1;
#define RB(field,n) do{if(codec_graph_rebase(g,&(field),0,(uint32_t)(n)))return -1;}while(0)
#define IN(field) do{if(codec_graph_rebase(g,&(field),1,0))return -1;}while(0)
    RB(f->alloc.alloc_buffer,0);
    if(f->alloc.alloc_buffer!=arena)return -1;
    IN(f->stream);IN(f->stream_start);IN(f->stream_end);
    codec_graph_mark(g,1); // inline enc.lin is explicitly bound by the owning decoder
#ifndef STB_VORBIS_NO_COMMENTS
    RB(f->vendor,1);
    if(f->comment_list_length<0||(unsigned)f->comment_list_length>bytes/sizeof(char *))return -1;
    RB(f->comment_list,(unsigned)f->comment_list_length*sizeof(char *));
    if(f->comment_list_length&&!f->comment_list)return -1;
    for(int n=0;n<f->comment_list_length;n++)RB(f->comment_list[n],1);
#endif
    RB(f->codebooks,(unsigned)f->codebook_count*sizeof *f->codebooks);
    RB(f->floor_config,(unsigned)f->floor_count*sizeof *f->floor_config);
    RB(f->residue_config,(unsigned)f->residue_count*sizeof *f->residue_config);
    RB(f->mapping,(unsigned)f->mapping_count*sizeof *f->mapping);
    if(!f->codebooks||!f->floor_config||!f->residue_config||!f->mapping)return -1;
    for(int n=0;n<f->codebook_count;n++){
        Codebook *c=&f->codebooks[n];
        RB(c->codeword_lengths,1);RB(c->multiplicands,1);RB(c->codewords,1);
        RB(c->sorted_codewords,1);RB(c->sorted_values,1);
    }
    for(int n=0;n<f->residue_count;n++){
        Residue *r=&f->residue_config[n];
        if(r->classbook>=f->codebook_count)return -1;
        int count=f->codebooks[r->classbook].entries;
        if(count<0||(unsigned)count>bytes/sizeof(void *))return -1;
        RB(r->classdata,(unsigned)count*sizeof(void *));RB(r->residue_books,1);
        if(r->classdata)for(int j=0;j<count;j++)RB(r->classdata[j],1);
    }
    for(int n=0;n<f->mapping_count;n++)RB(f->mapping[n].chan,(unsigned)f->channels*sizeof(MappingChannel));
    for(int n=0;n<STB_VORBIS_MAX_CHANNELS;n++){
        RB(f->channel_buffers[n],1);RB(f->outputs[n],0);RB(f->previous_window[n],1);
#ifndef STB_VORBIS_NO_DEFER_FLOOR
        RB(f->finalY[n],1);
#else
        RB(f->floor_buffers[n],1);
#endif
    }
    for(int n=0;n<2;n++){RB(f->A[n],1);RB(f->B[n],1);RB(f->C[n],1);RB(f->window[n],1);RB(f->bit_reverse[n],1);}
    RB(f->temp_lengths,0);RB(f->temp_codewords,0);RB(f->temp_values,0);RB(f->temp_mults,0);
#undef RB
#undef IN
    return codec_graph_check(g);
}
