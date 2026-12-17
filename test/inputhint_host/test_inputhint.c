// Host test of HNT1 (src/kernel/inputhint.c): device, family, swap, generation.
#include <stdio.h>
#include "../../src/kernel/inputhint.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static struct pin_input_hint get(void) { struct pin_input_hint h; inputhint_get(&h); return h; }
int main(void)
{
    struct pin_input_hint h = get();
    CHECK(h.size == 32 && h.device == PIN_HINT_DEV_KEYBOARD && h.pad_kind == 0 && h.generation == 1);
    uint32_t g = h.generation;
    inputhint_note(PIN_HINT_DEV_KEYBOARD, 0, 0);                 // no change: same generation
    CHECK(get().generation == g);
    inputhint_note(PIN_HINT_DEV_PAD, 6, 1);                      // a Switch pad, Nintendo layout
    h = get();
    CHECK(h.device == PIN_HINT_DEV_PAD && h.family == PIN_HINT_FAMILY_NINTENDO && h.pad_kind == 6 && (h.flags & PIN_HINT_F_SWAPPED));
    CHECK(h.generation == g + 1); g = h.generation;
    inputhint_note(PIN_HINT_DEV_PAD, 6, 0);                      // its layout changed to Xbox
    h = get(); CHECK(!(h.flags & PIN_HINT_F_SWAPPED) && h.generation == g + 1); g = h.generation;
    inputhint_note(PIN_HINT_DEV_KEYBOARD, 0, 0);                 // the pad's family stays
    h = get(); CHECK(h.device == PIN_HINT_DEV_KEYBOARD && h.family == PIN_HINT_FAMILY_NINTENDO && h.generation == g + 1); g = h.generation;
    inputhint_mouse(10, 10, 0, 0);                               // a nudge: not yet
    CHECK(get().device == PIN_HINT_DEV_KEYBOARD);
    inputhint_mouse(20, 15, 0, 0);                               // a push
    h = get(); CHECK(h.device == PIN_HINT_DEV_MOUSE && h.generation == g + 1); g = h.generation;
    inputhint_note(PIN_HINT_DEV_PAD, 4, 0);
    h = get(); CHECK(h.family == PIN_HINT_FAMILY_PLAYSTATION);
    inputhint_mouse(0, 0, 0, 1);                                 // a click counts at once
    CHECK(get().device == PIN_HINT_DEV_MOUSE);
    inputhint_note(PIN_HINT_DEV_PAD, 1, 0);
    CHECK(get().family == PIN_HINT_FAMILY_GENERIC);
    inputhint_note(PIN_HINT_DEV_PAD, 3, 0);
    CHECK(get().family == PIN_HINT_FAMILY_XBOX);
    printf(fails ? "inputhint: %d failed\n" : "inputhint: all checks passed\n", fails);
    return fails != 0;
}
