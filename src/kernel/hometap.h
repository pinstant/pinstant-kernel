// hometap.h - the Windows / Super / GUI key as the console's Home button, as
// a CLEAN TAP only (docs/home-key.md). Pure: one keyboard's boot reports in,
// the reports the rest of the system sees out. GPL-2.0-or-later.
//
// A tap is: the GUI key goes down with nothing else held, nothing else is
// pressed while it is down, and it comes up within HOMETAP_MAX_MS. It acts on
// release. While that is still possible the GUI bit is withheld, so a clean
// tap is never seen by a game or the shell at all. The moment it stops being
// possible (another key goes down, or it is held longer) the bit is shown,
// so Win+key chords and GUI as a held modifier work as before, the chord's
// other key arriving in the same report as the modifier.
#ifndef HOMETAP_H
#define HOMETAP_H
#include <stdint.h>

#define HOMETAP_MAX_MS 500
#define HOMETAP_GUI    0x88        // boot-report modifier bits: left GUI (0xE3), right GUI (0xE7)

struct hometap {
    uint8_t down;                  // GUI bits held
    uint8_t hidden;                // they are being withheld (a tap is still possible)
    uint32_t t0;                   // when the press started
};

// One report. `enabled`: the Windows key is a Home key (os_settings). out may
// be raw. Returns 1 when a clean tap has just completed.
int hometap_report(struct hometap *s, int enabled, const uint8_t raw[8], uint8_t out[8], uint32_t now_ms);
// Between reports: 1 = the key has now been held too long for a tap; send the
// keyboard's last raw report through hometap_report again (it is shown).
int hometap_tick(struct hometap *s, uint32_t now_ms);

#endif
