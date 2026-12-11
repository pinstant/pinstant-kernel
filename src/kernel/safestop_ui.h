// safestop_ui.h - the cards of the save-first stop (safestop.h): what it is
// doing, the question when a game cannot be saved, and "Safe to unplug".
// Pure drawing into an ARGB buffer (host-tested, test/safestop_host).
#ifndef SAFESTOP_UI_H
#define SAFESTOP_UI_H
#include <stdint.h>
#include "safestop.h"

#define SSC_W 760
#define SSC_H 340
enum { SSC_WORKING, SSC_CLOSING, SSC_ASK, SSC_UNPLUG };
struct safestop_card {
    int kind;               // SSC_*
    int how;                // SAFESTOP_RESTART / _POWEROFF
    int fail;               // SS_FAIL_* (SSC_ASK)
    int sel;                // focused button (SSC_ASK): 0 Go back, 1 stop anyway
    int unsaved;            // SSC_UNPLUG: a game's resume point was not written
    const char *game;       // its title ("" none)
};
// px: SSC_W x SSC_H, stride SSC_W. Non-premultiplied ARGB with rounded corners.
void safestop_card_draw(uint32_t *px, const struct safestop_card *c);
// The notice for an unattended restart that waits for a game (toast body,
// Status tab row): fail = SS_FAIL_*.
void safestop_wait_text(int fail, const char *title, char *out, int n);

#endif
