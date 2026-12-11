// Bounded memory decoder for short, fully loaded sound assets.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SOUNDFILE_H
#define SOUNDFILE_H
#include "pin_abi.h"
#define SOUND_FILE_INPUT_MAX (16u << 20)
#define SOUND_FILE_PCM_MAX (64u << 20)
struct sound_file_pcm { void *data; uint32_t bytes; struct pin_audio_fmt fmt; };
// Returns owned PCM on success; caller frees it. WAV PCM8/16/float32 and Ogg Vorbis.
int sound_file_decode(const void *data, uint32_t bytes, struct sound_file_pcm *out);
#endif
