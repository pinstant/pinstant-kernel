// Bounded stereo echo:250ms delay,50% wet,25% feedback at48kHz.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AUDIO_ECHO_H
#define AUDIO_ECHO_H
#include <stdint.h>
#define AUDIO_ECHO_DELAY 12000
#define AUDIO_ECHO_TAIL 48000
struct audio_echo {
    uint32_t at, tailing, remaining;
    int16_t delay[AUDIO_ECHO_DELAY * 2];
};
void audio_echo_mix(struct audio_echo *e, int32_t *l, int32_t *r);
int audio_echo_valid(const struct audio_echo *e);
#endif
