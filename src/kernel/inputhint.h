// inputhint.h - HNT1: the controller used last, for control hints
// (pin_hints.h, docs/control-hints.md). GPL-2.0-or-later.
#ifndef INPUTHINT_H
#define INPUTHINT_H
#include <stdint.h>
#include "pin_hints.h"
// A deliberate use of a device: a key or button going down, a stick past
// the deadzone (callers decide). device PIN_HINT_DEV_*; for a pad its
// PAD_KIND_* and whether its face buttons are swapped.
void inputhint_note(int device, int pad_kind, int swapped);
// Mouse reports: a button going down or the wheel counts at once; movement
// once it adds up to a deliberate push (so a nudged desk does not flip it).
void inputhint_mouse(int64_t dx, int64_t dy, int64_t wheel, uint32_t pressed);
int inputhint_get(struct pin_input_hint *out);
const void *inputhint_abi_table(uint32_t min_size);
#endif
