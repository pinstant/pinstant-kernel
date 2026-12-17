// audio_viz.h - what is playing, as a spectrum and a waveform, for music
// visualisers (os7/MUSIC-VIZ-PLAN.md 2.2; ABI entry 151 audio_viz_read).
//
// The mixer's pump (audio.c, core 0, the DMA period IRQ, under L_AUD) hands
// every frame the DMA has just played to audio_viz_push, which keeps the
// newest VIZ_N of them as mono in a ring, and only while somebody asked in
// the last second (otherwise it costs one flag test). The analysis runs on
// the CALLER's core, in audio_viz_analyse: Hann window, 2048-point FFT, the
// first 512 bins as bytes the way WebAudio's getByteFrequencyData makes them
// (smoothing 0.8 per 60 Hz frame, -100..-30 dB to 0..255), plus the newest
// 512 samples as bytes (128 = 0): Shadertoy's 512x2 music texture.
// No allocation, no locks the mixer waits for; host-testable (test/audio_viz).
// GPL-2.0-or-later.
#ifndef AUDIO_VIZ_H
#define AUDIO_VIZ_H

#include <stdint.h>

#define VIZ_N        2048u      // FFT size and ring length (48 kHz: 42.7 ms)
#define VIZ_BINS      512u      // bins kept: 0 .. 12 kHz in 23.4 Hz steps
#define VIZ_WAVE      512u      // waveform samples kept
#define VIZ_RATE    48000u
#define VIZ_MIN_DB   (-100.0)   // WebAudio AnalyserNode defaults
#define VIZ_MAX_DB    (-30.0)
#define VIZ_SMOOTH      0.8     // per 1/60 s
#define VIZ_IDLE_FRAMES 48000u  // the tap stops copying a second after the last read

// Producer (audio.c pump): `frames` stereo frames from `from` (an absolute
// frame count) in the shadow ring of ring_frames. master = the master gain
// 0..256 the samples were scaled by (undone here, so quiet playback still
// moves the picture; 0 = muted: zeros are stored).
void audio_viz_push(const int16_t *ring, uint32_t ring_frames, uint64_t from, uint32_t frames, int master);
void audio_viz_gap(void);       // frames were lost (DMA lap): the ring is not continuous

// Consumer: one analysis of the newest VIZ_N frames. dt_s = the time since
// the caller's previous call (scales the smoothing; <= 0 = one 60 Hz frame).
// flags out: AUDIO_VIZ_SILENT (RMS under -60 dBFS), AUDIO_VIZ_STALE (no new
// frames since the last call: no audio hardware, or nothing is pumped).
#define AUDIO_VIZ_SILENT 2u
#define AUDIO_VIZ_STALE  4u
struct audio_viz_result {
    uint32_t seq;               // the tap's frame count / 256 at the snapshot
    uint32_t flags;
    float    level;             // RMS 0..1 of the analysed frames
    uint8_t  fft[VIZ_BINS];
    uint8_t  wave[VIZ_WAVE];
};
void audio_viz_analyse(struct audio_viz_result *out, double dt_s);

// Tests / stats.
uint64_t audio_viz_frames(void);    // frames the tap has stored since boot
int      audio_viz_active(void);    // 1: copying (someone read in the last second)
void     audio_viz_reset(void);     // host tests: forget the ring and the smoothing

#endif
