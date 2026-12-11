// audenc.h - decoders for programs' encoded audio streams (rc11 stage 5,
// docs/audio-streams.md section 4): MP3 (minimp3), FLAC (dr_flac), AAC in
// ADTS (faad2, USE_AAC), Ogg Vorbis (stb_vorbis). audio.c owns the stream
// (the program's ring of compressed bytes, the kernel's PCM ring, markers)
// and calls enc_decode on core 0, under AUDIO_LOCK, on its decoder stack.
// Agent H. SPDX-License-Identifier: GPL-2.0-or-later
#ifndef AUDENC_H
#define AUDENC_H

#include <stdint.h>

#define ENC_MAX_FRAMES 5760                 // Opus maximum120ms at48kHz; bounded stereo PCM per step

struct enc;

// The compressed bytes a decode may use: ring[(head .. limit) % size].
// final = nothing comes after limit (a track marker, or the stream's end):
// the decoder finishes the track there.
struct enc_src {
    const uint8_t *ring;
    uint32_t size;
    uint64_t head, limit;
    int final;
};

enum {
    ENC_MORE = 0,        // needs more bytes (nothing decoded)
    ENC_DONE = -1,       // final and everything up to limit is used: the track is over
    ENC_AGAIN = -2,      // used some bytes (a header, a skipped frame): call again
};

int  enc_supported(uint32_t format);        // PIN_AUDIO_ENC_* -> 1 / 0
struct enc *enc_new(uint32_t format);       // 0 = no memory
void enc_free(struct enc *e);
// One step: > 0 = that many stereo s16 frames at *out (valid until the next
// call), at *rate; or ENC_MORE / ENC_DONE / ENC_AGAIN. Advances s->head.
int  enc_decode(struct enc *e, struct enc_src *s, const int16_t **out, uint32_t *rate);
void enc_track(struct enc *e);              // the next bytes start a new track (after a marker)
void enc_seek(struct enc *e);               // the next bytes are from anywhere in the track (a flush)
int enc_snapshot(const struct enc *e,int (*put)(const void *,uint64_t));
struct enc *enc_restore(int (*get)(void *,uint64_t));

#endif
