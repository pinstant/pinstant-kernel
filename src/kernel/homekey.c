// homekey.c - Home / Guide: short press = mini-dash, hold = dashboard.
// GPL-2.0-or-later (this project). Agent G.
//
// Both sources are tracked as levels plus press counts, so a tap shorter
// than a frame (press and release in the same poll) is still a short press,
// and a key that is still down when the program underneath changes (a hold
// that suspended the game and started the dashboard) produces no second
// press: only real up->down edges count, and the release of a press whose
// hold already fired does nothing.
#include "homekey.h"
#ifndef HOMEKEY_HOST
#include "kernel.h"
#include "gamepad.h"
#include "usbhid.h"
#endif

static struct {
    int kb;                     // keyboard Home level
    int kb_presses;             // up->down edges since the last tick
    int down;                   // either source down (as of the last tick)
    int fired;                  // this press's hold already ran
    uint32_t t0;                // when this press started
} hk;

#ifndef HOMEKEY_HOST
#include "os_settings.h"
int sysui_text_entry(void);                          // sysui.c: a text field of the mini-dash has the keyboard
// The editing Home key is the console's Home only while that choice is on,
// and never while a text field has the keyboard (there it is a typing key).
static int edit_home_is_home(void) { return os_settings_home_key(OS_HOME_EDIT_HOME) && !sysui_text_entry(); }
#else
static int edit_home_is_home(void) { return 1; }
#endif

// A Home key that arrives as a HID usage of its own, not in the boot report:
// the consumer page's AC Home, the "house" key (hidkeys.c reports it from
// the USB and Bluetooth paths). Called on whichever core read the report, so
// it only counts; the foreground takes the counts each frame and runs them
// through the same short / hold logic as a pad's Guide button.
static int usage_level;
static uint32_t usage_presses;
void homekey_usage(unsigned page, unsigned usage, int down)
{
    if (page != 0x0C || usage != 0x223) return;
    if (down) { __atomic_add_fetch(&usage_level, 1, __ATOMIC_RELEASE); __atomic_add_fetch(&usage_presses, 1, __ATOMIC_RELEASE); }
    else if (__atomic_sub_fetch(&usage_level, 1, __ATOMIC_ACQ_REL) < 0) __atomic_store_n(&usage_level, 0, __ATOMIC_RELEASE);
}
int homekey_usage_take(int *down)
{
    *down = __atomic_load_n(&usage_level, __ATOMIC_ACQUIRE) > 0;
    return (int)__atomic_exchange_n(&usage_presses, 0, __ATOMIC_ACQ_REL);
}

void homekey_key(int src, int down)
{
    if (src == HOMEKEY_KBD && down && !edit_home_is_home()) down = 0;
    if (src != HOMEKEY_KBD) return;
    down = down != 0;
    if (down && !hk.kb) hk.kb_presses++;
    hk.kb = down;
}

void homekey_tick(uint32_t now, int pad_down, int pad_presses)
{
    int presses = hk.kb_presses + pad_presses;
    hk.kb_presses = 0;
    int down = hk.kb || pad_down;
    if (!hk.down && down) {                          // a press starts
        hk.down = 1; hk.fired = 0; hk.t0 = now;
    } else if (!hk.down && presses) {                // pressed and released between two frames
        loader_overlay_toggle();
        return;
    } else if (hk.down && !down) {                   // released
        hk.down = 0;
        if (!hk.fired) loader_overlay_toggle();
        return;
    }
    if (hk.down && !hk.fired && now - hk.t0 >= HOME_HOLD_MS) {
        hk.fired = 1;
        loader_home_hold();
    }
}

#ifndef HOMEKEY_HOST
void homekey_frame(void)
{
    int pad_down = 0, pad_presses = 0;
#if USE_PADS
    pad_presses = gamepad_guide_taken();
    pad_down = gamepad_guide_down();
#endif
    pad_presses += usbhid_home_taps();               // clean taps of the Windows key: short presses (hometap.h)
    int house_down, house = homekey_usage_take(&house_down);   // the house key: press and hold, like Guide
    if (os_settings_home_key(OS_HOME_AC_HOME)) { pad_presses += house; pad_down |= house_down; }
    homekey_tick((uint32_t)(read_cntpct() * 1000ULL / read_cntfrq()), pad_down, pad_presses);
}
#endif
