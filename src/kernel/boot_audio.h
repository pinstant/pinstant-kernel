// Static generated boot cue; mixer/DMA own playback after start.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef BOOT_AUDIO_H
#define BOOT_AUDIO_H
#define AUDIO_BOOT_CUE_FRAMES 144000u
#define AUDIO_BOOT_CUE_RATE 48000u
#define AUDIO_BOOT_CUE_CHANNELS 2u
#define AUDIO_BOOT_CUE_MS 3000u
int audio_boot_cue_ready(void); // 1 hardware+asset ready,0 silent fallback
int audio_boot_cue_start(void); // 0 started/already playing,negative unavailable/full
void audio_boot_cue_stop(void); // safe if ended/reused; fades future mixing
#endif
