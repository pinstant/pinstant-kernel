// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef CODEC_VORBIS_STATE_H
#define CODEC_VORBIS_STATE_H
#include "../kernel/codec_state.h"
#define VORBIS_ARENA_NODE 101
#define VORBIS_INPUT_NODE 102
int codec_vorbis_graph_walk(struct codec_graph *g,uint32_t decoder_offset);
#endif
