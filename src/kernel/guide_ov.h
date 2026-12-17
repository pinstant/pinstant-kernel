// guide_ov.h - the guide overlay (docs/guide-overlay.md): a guide pinned to
// a game, drawn by the OS as a translucent side panel on HVS overlay slot 8
// while that game runs, scrolled with Select + buttons the game never sees.
// SPDX-License-Identifier: MIT
#ifndef GUIDE_OV_H
#define GUIDE_OV_H
#include <stdint.h>
#include <stddef.h>
#include "pin_guide.h"

#define GUIDE_OV_SLOT   8              // hvs.c OV_GUIDE: over the game's planes, under guest windows and the OS's own
#define GUIDE_PANEL_W   560
#define GUIDE_PANEL_HMAX 960
#define GUIDE_MARGIN_X  48             // the toasts' and the performance overlay's inset
#define GUIDE_MARGIN_Y  60
#define GUIDE_LINES_MAX 32768

// hvs.c build(): every display-list build. Nothing pinned: one load.
void guide_ov_prepare(void);
// gamepad.c commit(): a pad's new buttons -> what apps see (combos taken out).
uint32_t guide_ov_pad(int slot, uint32_t buttons);

// abi.c (GDO1), after checking the caller and its pointers.
int guide_ov_pin(const char *game, const char *title, const char *credit, const char *text, uint32_t len,
                 uint32_t line, uint32_t flags);
int guide_ov_unpin(void);
int guide_ov_where(struct pin_guide_where *out);
// abi.c: the GDO1 table, also handed out by guest_get_abi (microapps).
const void *guide_abi_table(uint32_t min_size);

// The Pi side (guide_ov.c, !HOST; host tests provide their own): 1 = the
// game in front runs with nothing of the OS's over it; its id copied.
int guide_src_front(char *id, size_t cap);
#endif
