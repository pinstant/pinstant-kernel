/* Preserve a departing program's RGB composition in kernel-owned memory. GPL-2.0-or-later. */
#ifndef DISPLAY_HOLD_H
#define DISPLAY_HOLD_H
#include "hvs.h"
#include <stdint.h>
void display_hold_rgb(void *dst, unsigned w, unsigned h, unsigned stride,
                      const struct hvs_plane *planes, unsigned count);
#endif
