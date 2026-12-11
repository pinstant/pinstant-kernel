// No allocation, locks or unbounded work in the per-frame effect.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio_echo.h"
static int16_t clamp(int32_t x) { return (int16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x); }
void audio_echo_mix(struct audio_echo *e, int32_t *l, int32_t *r)
{
    int32_t dl = e->delay[e->at * 2], dr = e->delay[e->at * 2 + 1];
    e->delay[e->at * 2] = clamp(*l + dl / 4);
    e->delay[e->at * 2 + 1] = clamp(*r + dr / 4);
    *l += dl / 2; *r += dr / 2;
    if (++e->at == AUDIO_ECHO_DELAY) e->at = 0;
}
int audio_echo_valid(const struct audio_echo *e)
{
    return e && e->at < AUDIO_ECHO_DELAY && e->tailing <= 1 && e->remaining <= AUDIO_ECHO_TAIL;
}
