// GPL-2.0-or-later
#ifndef SURFACE_H
#define SURFACE_H
#include "appplane.h"
// Main compositor thread only. Validated and clipped application planes.
int surface_resolve(uint32_t *dst, unsigned w, unsigned h, unsigned screen_w, unsigned screen_h,
                    const struct app_plane_hw *planes, int n);
#endif
