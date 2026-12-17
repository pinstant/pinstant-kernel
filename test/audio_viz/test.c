// Host test for audio_viz.c: the tap (ring, master undo, idle stop) and the
// analysis (bin of a tone, dB mapping, waveform bytes, flags). GPL-2.0-or-later.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_viz.h"

#define RING 4096u
static int16_t shadow[RING * 2];
static uint64_t pos;

// "play" n frames of a tone (amplitude a of full scale, after master gain m/256)
static void play(double hz, double a, int m, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        double v = a * sin(2 * 3.14159265358979 * hz * (double)(pos + i) / VIZ_RATE) * m / 256.0;
        int16_t s = (int16_t)lrint(v * 32767);
        shadow[((pos + i) % RING) * 2] = s;
        shadow[((pos + i) % RING) * 2 + 1] = s;
    }
    // the pump hands over 4 ms periods
    for (uint32_t done = 0; done < n; done += 192) {
        uint32_t k = n - done < 192 ? n - done : 192;
        audio_viz_push(shadow, RING, pos + done, k, m);
    }
    pos += n;
}

static int peak(const struct audio_viz_result *r)
{
    int b = 0;
    for (int i = 1; i < (int)VIZ_BINS; i++) if (r->fft[i] > r->fft[b]) b = i;
    return b;
}

int main(void)
{
    static struct audio_viz_result r;
    setvbuf(stdout, NULL, _IONBF, 0);
    audio_viz_reset();
    // nobody has asked yet: the tap does not copy
    play(1000, 0.5, 256, 4800);
    assert(!audio_viz_active() && audio_viz_frames() == 0);
    audio_viz_analyse(&r, 0);
    assert(r.flags & AUDIO_VIZ_SILENT);
    // asked: 1 kHz lands in bin 1000 / 23.4375 = 42.7
    play(1000, 0.5, 256, 4800);
    assert(audio_viz_active() && audio_viz_frames() == 4800);
    for (int i = 0; i < 30; i++) { play(1000, 0.5, 256, 800); audio_viz_analyse(&r, 1.0 / 60); }
    int b = peak(&r);
    printf("1 kHz: peak bin %d = %u, level %.3f, bin 200 = %u\n", b, r.fft[b], r.level, r.fft[200]);
    assert(b == 42 || b == 43);
    assert(r.fft[b] > 200 && r.fft[200] < r.fft[b] / 2);
    assert(!(r.flags & (AUDIO_VIZ_SILENT | AUDIO_VIZ_STALE)));
    assert(r.level > 0.3 && r.level < 0.4);                 // 0.5 / sqrt(2)
    int wmin = 255, wmax = 0;
    for (int i = 0; i < (int)VIZ_WAVE; i++) { if (r.wave[i] < wmin) wmin = r.wave[i]; if (r.wave[i] > wmax) wmax = r.wave[i]; }
    printf("wave %d..%d\n", wmin, wmax);
    assert(wmin < 70 && wmin > 55 && wmax > 185 && wmax < 200);   // 128 +- 64
    // no new frames: stale
    audio_viz_analyse(&r, 1.0 / 60);
    assert(r.flags & AUDIO_VIZ_STALE);
    // master volume is undone: quiet playback looks the same
    uint8_t loud = r.fft[b];
    for (int i = 0; i < 30; i++) { play(1000, 0.5, 64, 800); audio_viz_analyse(&r, 1.0 / 60); }
    printf("master 64: peak %u (was %u), level %.3f\n", r.fft[b], loud, r.level);
    assert(abs((int)r.fft[b] - (int)loud) <= 3 && r.level > 0.3);
    // muted (master 0): zeros, silent
    for (int i = 0; i < 60; i++) { play(1000, 0.5, 0, 800); audio_viz_analyse(&r, 1.0 / 60); }
    assert(r.flags & AUDIO_VIZ_SILENT);
    // a tone at 5 kHz moves the peak to bin 213
    for (int i = 0; i < 60; i++) { play(5000, 0.5, 256, 800); audio_viz_analyse(&r, 1.0 / 60); }
    printf("5 kHz: peak bin %d\n", peak(&r));
    assert(abs(peak(&r) - 213) <= 1);
    // nobody reads for over a second: the tap stops copying
    uint64_t before = audio_viz_frames();
    play(1000, 0.5, 256, VIZ_IDLE_FRAMES + 4800);
    assert(!audio_viz_active());
    uint64_t after = audio_viz_frames();
    play(1000, 0.5, 256, 9600);
    assert(audio_viz_frames() == after && after - before <= VIZ_IDLE_FRAMES + 192);
    audio_viz_analyse(&r, 0);               // asks again
    play(1000, 0.5, 256, 192);
    assert(audio_viz_active() && audio_viz_frames() == after + 192);
    // smoothing follows the caller's frame time: 30 fps decays like 60 fps
    audio_viz_reset();
    audio_viz_analyse(&r, 0);
    for (int i = 0; i < 60; i++) { play(1000, 0.01, 256, 800); audio_viz_analyse(&r, 1.0 / 60); }
    play(0, 0, 256, VIZ_N);                 // the whole window is silent now
    for (int i = 0; i < 6; i++) audio_viz_analyse(&r, 1.0 / 60);
    uint8_t d60 = r.fft[b];
    audio_viz_reset();
    audio_viz_analyse(&r, 0);
    for (int i = 0; i < 60; i++) { play(1000, 0.01, 256, 800); audio_viz_analyse(&r, 1.0 / 60); }
    play(0, 0, 256, VIZ_N);
    for (int i = 0; i < 3; i++) audio_viz_analyse(&r, 1.0 / 30);
    printf("decay 100 ms: 60 fps %u, 30 fps %u\n", d60, r.fft[b]);
    assert(abs((int)d60 - (int)r.fft[b]) <= 1 && d60 < 250);
    puts("audio_viz: OK");
    return 0;
}
