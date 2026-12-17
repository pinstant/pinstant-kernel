/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "dual.h"
void graphics_open(uint32_t *);
void graphics_close(void);
const char *graphics_status(void);
int CART_CALL graphics_begin(uint32_t);
int CART_CALL graphics_texture(unsigned,unsigned,unsigned,const uint32_t *);
int CART_CALL graphics_draw(const struct cart_vertex *,unsigned,unsigned,unsigned);
int CART_CALL graphics_finish(void);
