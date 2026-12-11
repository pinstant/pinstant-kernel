// GPL-2.0-or-later. Optional, bounded mirror of final played console PCM.
#ifndef AUDIO_MONITOR_H
#define AUDIO_MONITOR_H
#include <stdint.h>
#define AUDIO_MONITOR_RATE 48000u
#define AUDIO_MONITOR_FRAMES 960u
#define AUDIO_MONITOR_DISCONTINUITY 1u
#define AUDIO_MONITOR_OVERFLOW 2u
struct audio_monitor_packet {
    uint32_t sequence, flags;
    uint64_t first_frame;
    int16_t pcm[AUDIO_MONITOR_FRAMES * 2];
};
// Network owner controls consent. Changing state invalidates all old packets.
void audio_monitor_set(int enabled);
int audio_monitor_enabled(void);
// Sole producer: audio.c under L_AUD/IRQ masking. Never allocates or waits.
// Ring is the final post-gain stereo shadow; from is its absolute played frame.
void audio_monitor_push(const int16_t *ring, uint32_t ring_frames, uint64_t from, uint32_t frames);
void audio_monitor_gap(void); // same producer; known DMA lap/invalid played range
// Network consumer: nonblocking snapshot of the newest complete packet.
int audio_monitor_pending(void);
int audio_monitor_take(struct audio_monitor_packet *out);
#endif
