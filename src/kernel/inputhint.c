// inputhint.c - HNT1 side table: the controller used last, for control
// hints (pin_hints.h, docs/control-hints.md). Pure: usbhid.c, gamepad.c
// (through input_note_pad), vinput.c and inputdev.c (mice) report uses.
// The whole state is one 64-bit word, so readers never see half an update.
// GPL-2.0-or-later.
#include <string.h>
#include "inputhint.h"

#define MOUSE_PUSH 48                       // counts of travel that make a mouse "used"
// word: generation << 32 | flags << 24 | pad_kind << 16 | family << 8 | device
static uint64_t word = 1ull << 32;
static int64_t mouse_travel;

static int family_of(int kind)
{
    return kind == 4 || kind == 5 ? PIN_HINT_FAMILY_PLAYSTATION : kind == 6 ? PIN_HINT_FAMILY_NINTENDO
         : kind == 1 ? PIN_HINT_FAMILY_GENERIC : PIN_HINT_FAMILY_XBOX;
}

void inputhint_note(int device, int pad_kind, int swapped)
{
    uint64_t w = __atomic_load_n(&word, __ATOMIC_ACQUIRE), n;
    if (device != PIN_HINT_DEV_MOUSE) mouse_travel = 0;
    do {
        uint32_t lo = (uint32_t)w, gen = (uint32_t)(w >> 32);
        if (device == PIN_HINT_DEV_PAD)
            lo = (uint32_t)PIN_HINT_DEV_PAD | (uint32_t)family_of(pad_kind) << 8 | (uint32_t)(pad_kind & 0xFF) << 16
               | (swapped ? PIN_HINT_F_SWAPPED : 0u) << 24;
        else
            lo = (lo & ~0xFFu) | (uint32_t)(device & 0xFF);   // the pad's family stays for the next switch
        if (lo == (uint32_t)w) return;
        gen++;
        if (!gen) gen = 1;
        n = (uint64_t)gen << 32 | lo;
    } while (!__atomic_compare_exchange_n(&word, &w, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
}

void inputhint_mouse(int64_t dx, int64_t dy, int64_t wheel, uint32_t pressed)
{
    if ((uint8_t)__atomic_load_n(&word, __ATOMIC_ACQUIRE) == PIN_HINT_DEV_MOUSE) return;
    if (pressed || wheel) { inputhint_note(PIN_HINT_DEV_MOUSE, 0, 0); return; }
    mouse_travel += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    if (mouse_travel > MOUSE_PUSH) inputhint_note(PIN_HINT_DEV_MOUSE, 0, 0);
}

int inputhint_get(struct pin_input_hint *out)
{
    uint64_t w = __atomic_load_n(&word, __ATOMIC_ACQUIRE);
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->generation = (uint32_t)(w >> 32);
    out->device = (uint8_t)w;
    out->family = (uint8_t)(w >> 8);
    out->pad_kind = (uint16_t)(uint8_t)(w >> 16);
    out->flags = (uint32_t)(uint8_t)(w >> 24);
    return 0;
}
_Static_assert(sizeof(struct pin_input_hint) == 32, "HNT1 state layout");
