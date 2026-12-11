/* OS semantic canvas renderer; foreground-only, caller validates app memory.
 * GPL-2.0-or-later. */
#ifndef NATIVE_UI_RENDER_H
#define NATIVE_UI_RENDER_H
#include "pin_native_ui.h"
struct guest_theme;
/* Returns0 or PIN_E_INVAL. Preserves global sysui palette. No allocation,
 * presentation, app input or guest ownership changes. */
int native_ui_render_canvas(const struct pin_ui_frame *frame,const struct guest_theme *theme);
#endif
