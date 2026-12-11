// Explicit pointer fields only; floating-point PCM and scalars stay opaque.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "common.h"
#include "structs.h"
#include "codec_aac_state.h"
#if defined(MAIN_DEC) || defined(LTP_DEC) || defined(LD_DEC) || defined(SSR_DEC) || defined(DRM_PS) || defined(ALLOW_SMALL_FRAMELENGTH)
#error "Update the snapshot schema before enabling additional FAAD decoder profiles"
#endif
#define FOLLOW(field,type) codec_graph_follow(g,&(field),type,1)
int codec_aac_graph_walk(struct codec_graph *g)
{
    if(!g||codec_graph_type(g,0)!=AAC_ROOT)return -1;
    for(unsigned k=0;k<codec_graph_count(g);k++) switch(codec_graph_type(g,k)) {
    case AAC_RAW:break;
    case AAC_ROOT:{
        NeAACDecStruct *p=codec_graph_data(g,k,sizeof *p);
        if(!p||p->fr_channels>MAX_CHANNELS||p->fr_ch_ele>MAX_SYNTAX_ELEMENTS||p->frameLength>1024){codec_graph_fail(g);break;}
        codec_graph_follow(g,&p->sample_buffer,AAC_RAW,p->sample_buffer_size);
        codec_graph_follow(g,&p->fb,AAC_FB,sizeof *p->fb);
        codec_graph_follow(g,&p->drc,AAC_RAW,sizeof *p->drc);
        for(unsigned c=0;c<MAX_CHANNELS;c++){FOLLOW(p->time_out[c],AAC_RAW);FOLLOW(p->fb_intermed[c],AAC_RAW);}
#ifdef SBR_DEC
        for(unsigned c=0;c<MAX_SYNTAX_ELEMENTS;c++)codec_graph_follow(g,&p->sbr[c],AAC_SBR,sizeof *p->sbr[c]);
#endif
        break;
    }
    case AAC_FB:{
        fb_info *p=codec_graph_data(g,k,sizeof *p);if(!p)break;
        // Window and sine/cosine tables are immutable kernel-image pointers.
        codec_graph_follow(g,&p->mdct256,AAC_MDCT,sizeof *p->mdct256);
        codec_graph_follow(g,&p->mdct2048,AAC_MDCT,sizeof *p->mdct2048);break;
    }
    case AAC_MDCT:{
        mdct_info *p=codec_graph_data(g,k,sizeof *p);if(!p)break;
        if(p->N!=256&&p->N!=2048){codec_graph_fail(g);break;}
        codec_graph_follow(g,&p->cfft,AAC_FFT,sizeof *p->cfft);break;
    }
    case AAC_FFT:{
        cfft_info *p=codec_graph_data(g,k,sizeof *p);if(!p)break;
        if(p->n!=64&&p->n!=512){codec_graph_fail(g);break;}
        codec_graph_follow(g,&p->work,AAC_RAW,(uint32_t)p->n*sizeof(complex_t));
#ifndef FIXED_POINT
        codec_graph_follow(g,&p->tab,AAC_RAW,(uint32_t)p->n*sizeof(complex_t));
#endif
        break;
    }
#ifdef SBR_DEC
    case AAC_SBR:{
        sbr_info *p=codec_graph_data(g,k,sizeof *p);if(!p)break;
        for(unsigned c=0;c<2;c++){
            for(unsigned n=0;n<5;n++){FOLLOW(p->G_temp_prev[c][n],AAC_RAW);FOLLOW(p->Q_temp_prev[c][n],AAC_RAW);}
            codec_graph_follow(g,&p->qmfa[c],AAC_QMFA,sizeof *p->qmfa[c]);
            codec_graph_follow(g,&p->qmfs[c],AAC_QMFS,sizeof *p->qmfs[c]);
        }
#ifdef PS_DEC
        codec_graph_follow(g,&p->ps,AAC_PS,sizeof *p->ps);
#endif
        break;
    }
    case AAC_QMFA:{qmfa_info *p=codec_graph_data(g,k,sizeof *p);if(p)FOLLOW(p->x,AAC_RAW);break;}
    case AAC_QMFS:{qmfs_info *p=codec_graph_data(g,k,sizeof *p);if(p)FOLLOW(p->v,AAC_RAW);break;}
#ifdef PS_DEC
    case AAC_PS:{
        ps_info *p=codec_graph_data(g,k,sizeof *p);if(!p)break;
        FOLLOW(p->hyb,AAC_HYB);break;
    }
    case AAC_HYB:codec_aac_hybrid_walk(g,k);break;
#endif
#endif
    case AAC_PTRS:{
        uint32_t bytes=codec_graph_size(g,k);
        void **p=codec_graph_data(g,k,sizeof(void *));
        if(!p||bytes%sizeof(void *)||bytes/sizeof(void *)>64){codec_graph_fail(g);break;}
        for(unsigned n=0;n<bytes/sizeof(void *);n++)FOLLOW(p[n],AAC_RAW);
        break;
    }
    default:codec_graph_fail(g);break;
    }
    return codec_graph_check(g);
}
struct codec_graph *codec_aac_graph(void *decoder)
{
    size_t n=pin_codec_size(decoder);
    if(n!=sizeof(NeAACDecStruct))return 0;
    struct codec_graph *g=codec_graph_new();
    if(!g)return 0;
    if(codec_graph_add(g,decoder,(uint32_t)n,AAC_ROOT)<0||codec_aac_graph_walk(g)){codec_graph_delete(g);return 0;}
    return g;
}
