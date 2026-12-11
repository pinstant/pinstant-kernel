// Bounded Ogg Opus framing around the upstream fixed-point decoder.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef OPUS_STREAM_H
#define OPUS_STREAM_H
#include "audenc.h"
struct opus_stream;
struct opus_stream *opus_stream_new(void);
void opus_stream_free(struct opus_stream *o);
void opus_stream_reset(struct opus_stream *o, int seek);
int opus_stream_decode(struct opus_stream *o, struct enc_src *s, const int16_t **out, uint32_t *rate);
int opus_stream_snapshot(const struct opus_stream *o,int (*put)(const void *,uint64_t));
struct opus_stream *opus_stream_restore(int (*get)(void *,uint64_t)); // caller enforces same kernel image
#endif
