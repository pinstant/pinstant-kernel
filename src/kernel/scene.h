// Committed RGB layers, in logical screen coordinates. GPL-2.0-or-later.
#ifndef SCENE_H
#define SCENE_H
#include "sysui_glass.h"
#define SCENE_MAX 24
struct guest_theme;
enum scene_layer { SCENE_PANEL, SCENE_GUEST, SCENE_CARD };
// Borrowed until the next display operation. Never retain source pointers.
int scene_below(enum scene_layer layer, struct sg_plane out[SCENE_MAX]);
// Borrow an unscaled, opaque, topmost rectangle. Never ignore a
// partially overlapping or translucent layer to obtain a faster path.
const uint32_t *scene_opaque(const struct sg_plane *planes, int n, int x, int y, int w, int h, unsigned *pitch);
void scene_card(const struct guest_theme *theme, int x, int y, int w, int h, uint32_t *pixels);
void scene_prepare(void);
#endif
