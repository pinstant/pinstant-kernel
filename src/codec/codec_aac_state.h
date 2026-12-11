// Typed FAAD2 LC/SBR/PS heap graph; built with the decoder's own configuration.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef CODEC_AAC_STATE_H
#define CODEC_AAC_STATE_H
#include "../kernel/codec_state.h"
enum { AAC_RAW=1,AAC_ROOT,AAC_FB,AAC_MDCT,AAC_FFT,AAC_SBR,AAC_QMFA,AAC_QMFS,AAC_PS,AAC_HYB,AAC_PTRS };
struct codec_graph *codec_aac_graph(void *decoder);
int codec_aac_graph_walk(struct codec_graph *g);
void codec_aac_hybrid_walk(struct codec_graph *g,unsigned node);
#endif
