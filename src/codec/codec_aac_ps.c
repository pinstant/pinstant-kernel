// Compile the unchanged upstream source here so the snapshot schema uses its
// actual private hybrid-filter type, rather than duplicating that layout.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "../faad2/libfaad/ps_dec.c"
#include "codec_aac_state.h"
void codec_aac_hybrid_walk(struct codec_graph *g,unsigned node)
{
#ifdef PS_DEC
    hyb_info *p=codec_graph_data(g,node,sizeof *p);
    if(!p||p->frame_len>32){codec_graph_fail(g);return;}
    codec_graph_follow(g,&p->work,AAC_RAW,1);
    codec_graph_follow(g,&p->buffer,AAC_PTRS,5*sizeof(void *));
    codec_graph_follow(g,&p->temp,AAC_PTRS,p->frame_len*sizeof(void *));
#else
    (void)node;codec_graph_fail(g);
#endif
}
