// Typed codec heap graphs for same-kernel suspend images.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef CODEC_STATE_H
#define CODEC_STATE_H
#include <stddef.h>
#include <stdint.h>
void *pin_codec_alloc(size_t n);
void *pin_codec_calloc(size_t n, size_t size);
void *pin_codec_realloc(void *p, size_t n);
void pin_codec_free(void *p);
size_t pin_codec_size(const void *p);
struct codec_graph;
struct codec_graph *codec_graph_new(void);
void codec_graph_delete(struct codec_graph *g);
void codec_graph_release(struct codec_graph *g); // transfer loaded blocks to the decoder, discard metadata
int codec_graph_add(struct codec_graph *g, void *p, uint32_t bytes, uint32_t type);
int codec_graph_follow(struct codec_graph *g, void *pointer_field, uint32_t type, uint32_t minimum);
int codec_graph_rebase(struct codec_graph *g, void *pointer_field, unsigned target, uint32_t span);
int codec_graph_bind_external(struct codec_graph *g, unsigned node, void *data, uint32_t bytes);
void *codec_graph_data(struct codec_graph *g, unsigned node, uint32_t minimum);
uint32_t codec_graph_type(struct codec_graph *g, unsigned node);
uint32_t codec_graph_size(struct codec_graph *g, unsigned node);
unsigned codec_graph_count(struct codec_graph *g);
int codec_graph_check(struct codec_graph *g);
void codec_graph_fail(struct codec_graph *g);
void codec_graph_mark(struct codec_graph *g, unsigned node); // explicit external/inline ownership
int codec_graph_save(struct codec_graph *g, int (*put)(const void *, uint64_t));
struct codec_graph *codec_graph_load(int (*get)(void *, uint64_t));
#endif
