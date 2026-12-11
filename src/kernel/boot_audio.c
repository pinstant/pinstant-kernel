// No allocation/decode/filesystem work at boot: immutable3s PCM in rodata.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "boot_audio.h"
#include "audio.h"
#include <stdint.h>
extern const int16_t audio_boot_pcm[AUDIO_BOOT_CUE_FRAMES * AUDIO_BOOT_CUE_CHANNELS];
extern const unsigned char audio_boot_pcm_end[];
static int cue_voice = -1;
int audio_boot_cue_ready(void) {
    return audio_hw_ok() && ((uintptr_t)audio_boot_pcm_end - (uintptr_t)audio_boot_pcm) ==
                                AUDIO_BOOT_CUE_FRAMES * AUDIO_BOOT_CUE_CHANNELS * sizeof(int16_t);
}
int audio_boot_cue_start(void) {
    if (!audio_boot_cue_ready())
        return -1;
    if (audio_sample_playing(cue_voice, audio_boot_pcm))
        return 0;
    cue_voice = audio_play_now(audio_boot_pcm, AUDIO_BOOT_CUE_FRAMES, AUDIO_BOOT_CUE_RATE,
                               AUDIO_BOOT_CUE_CHANNELS, AUDIO_VOL_MAX, 0);
    return cue_voice < 0 ? cue_voice : 0;
}
void audio_boot_cue_stop(void) {
    audio_stop_sample(cue_voice, audio_boot_pcm);
    cue_voice = -1;
}
