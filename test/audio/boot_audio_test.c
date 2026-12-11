// Boot cue through the actual kernel sample/injection/mixer path. No playback.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "../../src/kernel/audio.h"
#include "../../src/kernel/boot_audio.h"
#include "../../src/kernel/hdmi_audio.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern const int16_t audio_boot_pcm[AUDIO_BOOT_CUE_FRAMES * 2];
extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) {
    (void)a;
    (void)v;
}
void dbg_loghex(const char *a, unsigned long v) {
    (void)a;
    (void)v;
}
static int own_voice(void) {
    for (int i = AUDIO_STREAMS; i < AUDIO_KVOICES; i++)
        if (audio_sample_playing(i, audio_boot_pcm))
            return i;
    return -1;
}
static int count(void) {
    int n = 0;
    for (int i = AUDIO_STREAMS; i < AUDIO_KVOICES; i++)
        n += audio_playing(i) != 0;
    return n;
}
int main(void) {
    assert(!audio_boot_cue_ready() && audio_boot_cue_start() < 0);
    audio_boot_cue_stop();
    host_hda_pos = 0;
    assert(!audio_init());
    audio_set_master(256);
    audio_mute(0);
    assert(audio_boot_cue_ready() && !audio_boot_cue_start());
    int id = own_voice();
    assert(id >= 0 && count() == 1);
    assert(!audio_boot_cue_start() && own_voice() == id && count() == 1);
    size_t samples = (AUDIO_BOOT_CUE_FRAMES + 1024) * 2;
    int16_t *out = calloc(samples, sizeof *out);
    assert(out);
    audio_mix(out, AUDIO_BOOT_CUE_FRAMES + 1024);
    assert(!memcmp(out, audio_boot_pcm, AUDIO_BOOT_CUE_FRAMES * 4));
    for (size_t i = AUDIO_BOOT_CUE_FRAMES * 2; i < samples; i++)
        assert(!out[i]);
    int peak = 0;
    for (unsigned i = 0; i < AUDIO_BOOT_CUE_FRAMES * 2; i++) {
        int x = abs(audio_boot_pcm[i]);
        if (x > peak)
            peak = x;
    }
    assert(peak == 16383 && !audio_boot_pcm[0] && !audio_boot_pcm[1] &&
           !audio_boot_pcm[AUDIO_BOOT_CUE_FRAMES * 2 - 1] && !audio_boot_pcm[AUDIO_BOOT_CUE_FRAMES * 2 - 2]);
    assert(own_voice() < 0 && count() == 0);
    // The saved voice index may now belong to another UI sound. A cue stop
    // must not affect that new sample, including its5ms stop-fade path.
    static const int16_t other[] = {4000, -4000, 2000, -2000};
    int reused = audio_play(other, 4, 48000, 1, 256, 0, 1);
    assert(reused == id);
    audio_boot_cue_stop();
    assert(audio_playing(reused));
    audio_stop(reused);
    assert(!audio_init() && !audio_boot_cue_start());
    audio_mix(out, 20000);
    assert(own_voice() >= 0);
    audio_boot_cue_stop();
    audio_mix(out, 1024);
    for (unsigned i = 512; i < 2048; i++)
        assert(!out[i]);
    assert(own_voice() < 0);
    assert(!audio_init());
    int held[AUDIO_KVOICES - AUDIO_STREAMS];
    for (unsigned i = 0; i < sizeof held / sizeof *held; i++) {
        held[i] = audio_play(other, 4, 48000, 1, 256, 0, 1);
        assert(held[i] >= 0);
    }
    assert(audio_boot_cue_start() == -2 && count() == AUDIO_KVOICES - AUDIO_STREAMS);
    for (unsigned i = 0; i < sizeof held / sizeof *held; i++)
        audio_stop(held[i]);
    // With a running pump, start injects into the already-filled DMA ring.
    // Plain audio_play would leave that ring entirely silent until another pump.
    assert(!audio_init());
    audio_pump();
    const uint32_t *ring = host_hda_ring();
    for (unsigned i = 0; i < HDA_RING_FRAMES * 2; i++)
        assert((int16_t)(ring[i] >> 12) == 0);
    assert(!audio_boot_cue_start());
    int nonzero = 0;
    for (unsigned i = 0; i < HDA_RING_FRAMES * 2; i++)
        if ((int16_t)(ring[i] >> 12))
            nonzero++;
    assert(nonzero > 100);
    audio_boot_cue_stop();
    free(out);
    puts("boot cue: exact144000-frame stereo PCM, safe peak/edges, actual audio_play completion, idempotent "
         "start, stale-slot stop, fade, full slots and immediate DMA injection passed");
    return 0;
}
