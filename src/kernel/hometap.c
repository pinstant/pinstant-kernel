// hometap.c - the clean-tap rule for the GUI key (hometap.h). GPL-2.0-or-later.
#include "hometap.h"
#include <string.h>

int hometap_report(struct hometap *s, int enabled, const uint8_t raw[8], uint8_t out[8], uint32_t now_ms)
{
    uint8_t gui = raw[0] & HOMETAP_GUI;
    int others = (raw[0] & (uint8_t)~HOMETAP_GUI) != 0, tap = 0;
    for (int i = 2; i < 8; i++) if (raw[i]) others = 1;
    if (out != raw) memcpy(out, raw, 8);
    if (!enabled) { s->down = 0; s->hidden = 0; return 0; }
    if (gui && !s->down) {                           // the press starts: a tap only if it starts alone
        s->down = gui; s->t0 = now_ms; s->hidden = !others;
    } else if (gui) {
        if (others || gui != s->down || now_ms - s->t0 > HOMETAP_MAX_MS) s->hidden = 0;   // chorded, both GUI keys, or held long
        s->down = gui;
    } else if (s->down) {                            // released
        tap = s->hidden && !others && now_ms - s->t0 <= HOMETAP_MAX_MS;
        s->down = 0; s->hidden = 0;
    }
    if (s->hidden) out[0] &= (uint8_t)~HOMETAP_GUI;
    return tap;
}

int hometap_tick(struct hometap *s, uint32_t now_ms)
{
    if (!s->down || !s->hidden || now_ms - s->t0 <= HOMETAP_MAX_MS) return 0;
    s->hidden = 0;
    return 1;
}
