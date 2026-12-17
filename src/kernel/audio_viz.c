// audio_viz.c - spectrum and waveform of what is playing (audio_viz.h).
// GPL-2.0-or-later.
#include "audio_viz.h"
#include <math.h>
#include <string.h>

// ------------------------------------------------------------ the tap ----
// Producer: only audio.c's pump (core 0, L_AUD held). Consumer: whoever calls
// audio_viz_analyse, on any core. The ring is written ahead of `stored`
// (release); a reader copies the VIZ_N samples before the `stored` it read
// (acquire). The producer adds about 192 frames per 4 ms period, the copy
// takes a few microseconds, so a torn window is at most a few samples at
// its oldest end: harmless for a picture.
static int16_t ring[VIZ_N];
static uint64_t stored;             // samples written since boot
static uint32_t asked;              // set by a reader, cleared by the producer
static uint32_t idle;               // frames played since the last read
static int copying;

void audio_viz_push(const int16_t *src, uint32_t ring_frames, uint64_t from, uint32_t frames, int master)
{
    if (__atomic_exchange_n(&asked, 0, __ATOMIC_ACQUIRE)) { idle = 0; copying = 1; }
    if (!copying || !src || !ring_frames || !frames) return;
    idle += frames;
    if (idle > VIZ_IDLE_FRAMES) { copying = 0; return; }
    if (frames > VIZ_N) { from += frames - VIZ_N; frames = VIZ_N; }
    // undo the master gain (master * 256 = unity 65536): q = 65536 / master
    int32_t q = master > 0 ? (int32_t)((256u * 256u) / (uint32_t)master) : 0;
    uint64_t w = stored;
    for (uint32_t i = 0; i < frames; i++) {
        const int16_t *f = src + (uint32_t)((from + i) % ring_frames) * 2;
        int32_t m = ((int32_t)f[0] + f[1]) >> 1;
        m = (int32_t)(((int64_t)m * q) >> 8);
        if (m > 32767) m = 32767;
        if (m < -32768) m = -32768;
        ring[(uint32_t)(w + i) % VIZ_N] = (int16_t)m;
    }
    __atomic_store_n(&stored, w + frames, __ATOMIC_RELEASE);
}

void audio_viz_gap(void) { /* the ring simply carries on: a gap shows as one odd frame */ }

uint64_t audio_viz_frames(void) { return __atomic_load_n(&stored, __ATOMIC_ACQUIRE); }
int audio_viz_active(void) { return copying; }

// ------------------------------------------------------- the analysis ----
static float tw_c[VIZ_N / 2], tw_s[VIZ_N / 2], win[VIZ_N];
static uint16_t rev[VIZ_N];
static float re[VIZ_N], im[VIZ_N];
static float smooth[VIZ_BINS];
static uint64_t last_stored = ~0ull;
static int tables;

static void make_tables(void)
{
    const double pi = 3.14159265358979323846;
    for (uint32_t k = 0; k < VIZ_N / 2; k++) {
        tw_c[k] = (float)cos(2 * pi * k / VIZ_N);
        tw_s[k] = (float)-sin(2 * pi * k / VIZ_N);
    }
    // WebAudio's Blackman window would be closer still; Hann is what the plan
    // names and is indistinguishable at 8 bits for music.
    for (uint32_t n = 0; n < VIZ_N; n++) win[n] = (float)(0.5 - 0.5 * cos(2 * pi * n / VIZ_N));
    uint32_t bits = 0;
    while ((1u << bits) < VIZ_N) bits++;
    for (uint32_t i = 0; i < VIZ_N; i++) {
        uint32_t r = 0;
        for (uint32_t b = 0; b < bits; b++) if (i & (1u << b)) r |= 1u << (bits - 1 - b);
        rev[i] = (uint16_t)r;
    }
    tables = 1;
}

static void fft(void)
{
    for (uint32_t i = 0; i < VIZ_N; i++)
        if (rev[i] > i) { float t = re[i]; re[i] = re[rev[i]]; re[rev[i]] = t; t = im[i]; im[i] = im[rev[i]]; im[rev[i]] = t; }
    for (uint32_t len = 2; len <= VIZ_N; len <<= 1) {
        uint32_t half = len >> 1, step = VIZ_N / len;
        for (uint32_t i = 0; i < VIZ_N; i += len)
            for (uint32_t j = 0; j < half; j++) {
                float wr = tw_c[j * step], wi = tw_s[j * step];
                float xr = re[i + j + half], xi = im[i + j + half];
                float tr = xr * wr - xi * wi, ti = xr * wi + xi * wr;
                re[i + j + half] = re[i + j] - tr; im[i + j + half] = im[i + j] - ti;
                re[i + j] += tr; im[i + j] += ti;
            }
    }
}

void audio_viz_reset(void)
{
    memset(ring, 0, sizeof ring);
    memset(smooth, 0, sizeof smooth);
    stored = 0; idle = 0; copying = 0; asked = 0;
    last_stored = ~0ull;
}

void audio_viz_analyse(struct audio_viz_result *out, double dt_s)
{
    __atomic_store_n(&asked, 1, __ATOMIC_RELEASE);
    if (!tables) make_tables();
    uint64_t w = __atomic_load_n(&stored, __ATOMIC_ACQUIRE);
    out->flags = 0;
    if (w == last_stored) out->flags |= AUDIO_VIZ_STALE;
    last_stored = w;
    out->seq = (uint32_t)(w >> 8);
    double sum = 0;
    for (uint32_t n = 0; n < VIZ_N; n++) {
        float s = (float)ring[(uint32_t)(w + n) % VIZ_N] * (1.0f / 32768.0f);   // oldest first
        sum += (double)s * s;
        re[n] = s * win[n];
        im[n] = 0;
    }
    for (uint32_t i = 0; i < VIZ_WAVE; i++) {
        int v = 128 + (ring[(uint32_t)(w - VIZ_WAVE + i) % VIZ_N] >> 8);
        out->wave[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    double rms = sqrt(sum / VIZ_N);
    out->level = (float)rms;
    if (rms < 0.001) out->flags |= AUDIO_VIZ_SILENT;
    fft();
    if (dt_s <= 0 || dt_s > 1) dt_s = 1.0 / 60;
    float k = (float)pow(VIZ_SMOOTH, dt_s * 60);
    const float scale = 1.0f / VIZ_N;                // WebAudio: |X[k]| / N
    const double span = 255.0 / (VIZ_MAX_DB - VIZ_MIN_DB);
    for (uint32_t b = 0; b < VIZ_BINS; b++) {
        float mag = sqrtf(re[b] * re[b] + im[b] * im[b]) * scale;
        smooth[b] = k * smooth[b] + (1 - k) * mag;
        double db = smooth[b] > 1e-12f ? 20.0 * log10((double)smooth[b]) : -240.0;
        double v = (db - VIZ_MIN_DB) * span;
        out->fft[b] = (uint8_t)(v <= 0 ? 0 : v >= 255 ? 255 : (int)v);
    }
}
