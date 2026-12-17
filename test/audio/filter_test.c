// Host test of the owner filter (src/kernel/audio_filter.h and audio.c's
// ax_owner_filter; docs/audio-filter.md): "outside the club" for a game
// under the dashboard. Bypass is bit-exact, the muffled response is the
// 4-pole Butterworth it claims, every transition (also a reversed one) is
// free of steps, shut is exact silence with the stream still consumed, one
// program's filter leaves another's audio alone, media programs are exempt,
// and long runs stay bounded. With a directory argument it also renders the
// listening previews (WAV). test/audio/build.sh.
#define _CRT_SECURE_NO_WARNINGS                   // (fopen, on a Windows host)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "../../src/kernel/audio.h"
#include "../../src/kernel/audio_filter.h"
#include "../../src/kernel/hdmi_audio.h"

extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int game, other, media_game;               // owners (the programs)
// audio_filter_ctl.c's policy, as the test wants it: media_game has a media session
int audio_filter_policy_exempt(const void *owner) { return owner == &media_game; }

static double now_s(void)
{
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}
static struct pin_audio_fmt fmt(uint32_t rate, int ch, int f)
{
    struct pin_audio_fmt x = { rate, (uint16_t)ch, (uint16_t)f, { 0, 0 } };
    return x;
}
static unsigned rnd_state = 1;
static unsigned rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8; }

// A looping sound for `owner`: -> voice handle.
static int loop_sound(const void *owner, const int16_t *pcm, uint32_t frames, uint32_t rate, int ch, int vol)
{
    struct pin_audio_fmt f = fmt(rate, ch, AX_S16);
    int s = ax_sound_load(owner, pcm, frames * 2 * (uint32_t)ch, &f);
    struct pin_voice_cfg c = { 0 };
    c.size = sizeof c; c.flags = PIN_VOICE_LOOP; c.volume = vol;
    int h = ax_play(owner, s, &c);
    CHECK(s >= 0 && h >= 0, "sound %d voice %d", s, h);
    return h;
}

#define SINE_FRAMES 4800                           // 0.1 s: whole cycles of every test frequency
static int16_t sine_pcm[8][SINE_FRAMES];
static const int16_t *sine(int slot, double hz, int amp)
{
    for (int i = 0; i < SINE_FRAMES; i++) sine_pcm[slot][i] = (int16_t)lrint(amp * sin(2 * M_PI * hz * i / 48000.0));
    return sine_pcm[slot];
}
// Amplitude of `hz` in x[0..n) (left channel of interleaved stereo).
static double amp_of(const int16_t *x, int n, double hz)
{
    double s = 0, c = 0;
    for (int i = 0; i < n; i++) { double ph = 2 * M_PI * hz * i / 48000.0; s += x[2 * i] * sin(ph); c += x[2 * i] * cos(ph); }
    return 2 * sqrt(s * s + c * c) / n;
}
static double butter4_db(double fc, double f)
{
    double w = tan(M_PI * f / 48000.0) / tan(M_PI * fc / 48000.0);
    return -10 * log10(1 + pow(w, 8));
}
static int max_step(const int16_t *x, int n, int ch)
{
    int m = 0;
    for (int i = 1; i < n; i++) { int d = abs(x[2 * i + ch] - x[2 * (i - 1) + ch]); if (d > m) m = d; }
    return m;
}

static int16_t out[48000 * 2 * 20], ref[48000 * 2 * 20], part[48000 * 2 * 20];

// ---- 1. open is today's mixer, bit for bit; one program's filter is its own ----
static int16_t noise44[44100 * 2], ring32[32000];
static void scene(const void *a, const void *b, int filter, int16_t *dst, int frames)
{
    // a: a 44.1 kHz stereo noise loop (the sinc resampler), a 32 kHz mono stream it feeds, a voice with echo
    // b: a 440 Hz loop
    audio_init();
    int stream = -1;
    unsigned fed = 0;
    if (a) {
        loop_sound(a, noise44, 44100, 44100, 2, 20000);
        struct pin_stream_cfg c = { 0 };
        c.size = sizeof c; c.fmt = fmt(32000, 1, AX_S16);
        c.ring = (uint64_t)(uintptr_t)ring32; c.ring_bytes = sizeof ring32;
        stream = ax_stream_create(a, &c);
        struct pin_audio_fmt f = fmt(48000, 1, AX_S16);
        int s = ax_sound_load(a, sine(1, 1000, 6000), SINE_FRAMES * 2, &f);
        struct pin_voice_cfg vc = { 0 };
        vc.size = sizeof vc; vc.flags = PIN_VOICE_LOOP; vc.volume = 30000; vc.effect = PIN_AUDIO_EFFECT_ECHO;
        CHECK(stream >= 0 && ax_play(a, s, &vc) >= 0, "scene voices");
    }
    if (b) loop_sound(b, sine(0, 440, 5000), SINE_FRAMES, 48000, 1, 65536);
    for (int at = 0; at < frames; at += 400) {
        if (a) {
            int16_t chunk[512];
            for (int k = 0; k < 512; k++) chunk[k] = (int16_t)(4000 * sin(2 * M_PI * 150 * (fed + (unsigned)k) / 32000.0));
            int64_t r = ax_stream_write(a, stream, chunk, sizeof chunk);
            if (r > 0) fed += (unsigned)(r / 2);
        }
        if (filter && a) {
            if (at == 20000) CHECK(ax_owner_filter(a, AX_FILTER_MUFFLED, 100) == 0, "muffle");
            if (at == 40000) CHECK(ax_owner_filter(a, AX_FILTER_CLOSED, 50) == 0, "close");
            if (at == 60000) CHECK(ax_owner_filter(a, AX_FILTER_OPEN, 100) == 0, "open");
        }
        audio_mix(dst + 2 * at, 400);
    }
}
static void test_bypass(void)
{
    const int N = 100000;
    rnd_state = 7;
    for (int i = 0; i < 44100 * 2; i++) noise44[i] = (int16_t)((int)(rnd() % 20001) - 10000);
    scene(&game, &other, 0, ref, N);                           // nobody filtered
    scene(&game, &other, 1, out, N);                           // game: open -> muffled -> shut -> open
    struct ax_filter_info fi;
    ax_filter_info(&fi);
    CHECK(!memcmp(out, ref, 20000 * 4), "before the first change the output is the unfiltered mixer's, bit for bit");
    int from = 60000 + 4800 + FLT_XF + 2 * FLT_SUB + 400;      // the ramp, the cross-fade back, one block
    CHECK(!memcmp(out + 2 * from, ref + 2 * from, (size_t)(N - from) * 4), "open again: bit-exact from %.1f ms after the ramp", (from - 64800) / 48.0);
    CHECK(fi.voices_filtering == 0 && fi.voices_closed == 0 && fi.owners_muffled == 0, "open again: no voice runs a filter (%u / %u)", fi.voices_filtering, fi.voices_closed);
    int differ = 0;
    for (int i = 30000 * 2; i < 40000 * 2; i++) differ += out[i] != ref[i];
    CHECK(differ > 15000, "muffled: the output did change (%d samples)", differ);
    // independence: [game filtered + other] == [game filtered alone] + [other alone], exactly
    scene(&game, 0, 1, part, N);
    scene(0, &other, 0, ref, N);
    int bad = 0;
    for (int i = 0; i < N * 2; i++) bad += out[i] != part[i] + ref[i];
    CHECK(bad == 0, "the other program's audio is untouched while the game is filtered (%d samples differ)", bad);
    printf("  bypass: bit-exact before and %.1f ms after a full open -> muffled -> shut -> open cycle; other program untouched\n", (from - 64800) / 48.0);
}

// ---- 2. the muffled response -------------------------------------------------
static void test_response(void)
{
    static const double hz[] = { 50, 100, 200, 300, 500, 1000, 2000, 5000 };
    const double gain_db = 20 * log10(AX_FILTER_DEF_GAIN_Q12 / 4096.0);
    printf("  muffled (300 Hz, %.2f dB): ", gain_db);
    for (unsigned k = 0; k < sizeof hz / sizeof hz[0]; k++) {
        audio_init();
        loop_sound(&game, sine(0, hz[k], 20000), SINE_FRAMES, 48000, 1, 65536);
        CHECK(ax_owner_filter(&game, AX_FILTER_MUFFLED, 5) == 0, "muffle");
        audio_mix(out, 48000);
        double got = 20 * log10(amp_of(out + 2 * 24000, 24000, hz[k]) / 20000.0 + 1e-12);
        double want = butter4_db(300, hz[k]) + gain_db;
        printf("%g Hz %.1f dB%s", hz[k], got < -99 ? -99.0 : got, k + 1 < sizeof hz / sizeof hz[0] ? ", " : "\n");
        if (want > -70) CHECK(fabs(got - want) < 0.3, "%g Hz: %.2f dB, a 4-pole Butterworth at 300 Hz with -6 dB gives %.2f", hz[k], got, want);
        else CHECK(got < -70, "%g Hz: %.2f dB, should be below -70", hz[k], got);
    }
    // the tunables move it: 600 Hz, unity gain
    audio_init();
    ax_filter_tune(600, 4096);
    loop_sound(&game, sine(0, 600, 20000), SINE_FRAMES, 48000, 1, 65536);
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 5);
    audio_mix(out, 48000);
    double at600 = 20 * log10(amp_of(out + 2 * 24000, 24000, 600) / 20000.0);
    CHECK(fabs(at600 + 3.01) < 0.3, "tuned to 600 Hz, 0 dB: -3 dB at 600 Hz (%.2f)", at600);
    ax_filter_tune(150, 1024);                                // live: a muffled program follows within 100 ms
    audio_mix(out, 48000);
    double live = 20 * log10(amp_of(out + 2 * 24000, 24000, 600) / 20000.0);
    CHECK(fabs(live - (butter4_db(150, 600) - 12.04)) < 0.5, "retuned while muffled: 150 Hz, -12 dB (%.2f, want %.2f)", live, butter4_db(150, 600) - 12.04);
    struct ax_filter_info fi;
    ax_filter_info(&fi);
    CHECK(fi.muffled_hz == 150 && fi.muffled_gain_q12 == 1024 && fi.owners_muffled == 1 && fi.voices_filtering == 1, "info reports the tuning and one filtered voice");
    ax_filter_tune(AX_FILTER_DEF_HZ, AX_FILTER_DEF_GAIN_Q12);
    printf("  tunables: 600 Hz / 0 dB gives %.2f dB at 600 Hz; retuned live to 150 Hz / -12 dB gives %.1f dB\n", at600, live);
}

// ---- 3. no steps: every transition, also reversed half way -------------------
static void test_ramps(void)
{
    // A 220 Hz tone (it passes every state but shut) and a 3 kHz tone, in
    // turn. Unfiltered, neither moves more than its own slope from one
    // sample to the next; nothing the filter does may exceed that.
    static const struct { double hz; int amp; } tone[] = { { 220, 20000 }, { 3000, 12000 } };
    for (int t = 0; t < 2; t++) {
        audio_init();
        loop_sound(&game, sine(0, tone[t].hz, tone[t].amp), SINE_FRAMES, 48000, 1, 65536);
        int slope = (int)(2 * M_PI * tone[t].hz / 48000.0 * tone[t].amp) + 2;
        // the user's sequence: open -> muffled -> shut -> muffled -> open
        static const int seq[] = { AX_FILTER_MUFFLED, AX_FILTER_CLOSED, AX_FILTER_MUFFLED, AX_FILTER_OPEN };
        int n = 0;
        audio_mix(out, 9600); n += 9600;
        for (int k = 0; k < 4; k++) { ax_owner_filter(&game, (uint32_t)seq[k], 300); audio_mix(out + 2 * n, 24000); n += 24000; }
        int worst = max_step(out, n, 0);
        CHECK(worst <= slope + slope / 50, "%g Hz, the full sequence: largest step %d, the tone's own is %d", tone[t].hz, worst, slope);
        // 400 changes at random moments, most of them in the middle of the
        // last ramp: first with ramps of 50..450 ms, then with the shortest
        // ones (5..50 ms: there the gain ramp and the cutoff crossing the
        // tone add their own slope, so the limit is twice the tone's; a real
        // discontinuity would be many times that)
        rnd_state = 1234 + (unsigned)t;
        int rworst[2] = { 0, 0 }, peak = 0;
        int16_t last[2] = { out[2 * n - 2], out[2 * n - 1] };
        for (int fast = 0; fast < 2; fast++)
            for (int k = 0; k < 400; k++) {
                uint32_t ramp = fast ? 5 + rnd() % 46 : 50 + rnd() % 400;
                ax_owner_filter(&game, rnd() % 3, ramp);
                int len = 1 + (int)(rnd() % (k % 5 ? ramp * 48 / 2 : ramp * 48 * 2));
                if (len > 48000) len = 48000;
                audio_mix(out + 2, (uint32_t)len);
                out[0] = last[0]; out[1] = last[1];
                int s = max_step(out, len + 1, 0);
                if (s > rworst[fast]) rworst[fast] = s;
                for (int i = 0; i < len; i++) if (abs(out[2 + 2 * i]) > peak) peak = abs(out[2 + 2 * i]);
                last[0] = out[2 * len]; last[1] = out[2 * len + 1];
            }
        CHECK(rworst[0] <= slope + slope / 20, "%g Hz, 400 interrupted ramps of 50..450 ms: largest step %d, the tone's own is %d", tone[t].hz, rworst[0], slope);
        CHECK(rworst[1] <= 2 * slope, "%g Hz, 400 interrupted ramps of 5..50 ms: largest step %d, the tone's own is %d", tone[t].hz, rworst[1], slope);
        CHECK(peak <= tone[t].amp + tone[t].amp / 50, "%g Hz: never more than 2 %% over the tone (%d of %d)", tone[t].hz, peak, tone[t].amp);
        printf("  ramps, %g Hz tone (own largest step %d): %d in the full sequence, %d across 400 interrupted 50..450 ms ramps, %d across 400 of 5..50 ms; peak %d of %d\n",
               tone[t].hz, slope, worst, rworst[0], rworst[1], peak, tone[t].amp);
    }
    // a ramp takes the time it was given: open -> shut in 200 ms
    audio_init();
    loop_sound(&game, sine(0, 220, 20000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 4800);
    ax_owner_filter(&game, AX_FILTER_CLOSED, 200);
    audio_mix(out, 24000);
    int last = -1;
    for (int i = 0; i < 24000; i++) if (out[2 * i] || out[2 * i + 1]) last = i;
    CHECK(last > 48 * 150 && last < 48 * 201, "shut in 200 ms: the last sound is at %.1f ms", last / 48.0);
    // muffled -> open half way, back to muffled: the gain is never above its start
    audio_init();
    loop_sound(&game, sine(0, 100, 20000), SINE_FRAMES, 48000, 1, 65536);
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 5); audio_mix(out, 9600);
    ax_owner_filter(&game, AX_FILTER_OPEN, 300); audio_mix(out, 7200);       // half of it
    double mid = amp_of(out + 2 * 6720, 480, 100) / 20000.0;
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 300); audio_mix(out, 480);
    double just = amp_of(out, 480, 100) / 20000.0;
    audio_mix(out, 24000);
    double end = amp_of(out + 2 * 19200, 4800, 100) / 20000.0;
    CHECK(mid > 0.70 && mid < 0.78 && fabs(just - mid) < 0.02 && fabs(end - 0.5) < 0.01,
          "reversed half way: gain %.3f at the turn, %.3f just after, %.3f at the end", mid, just, end);
    printf("  reversal: gain %.3f at the turn, %.3f in the next 10 ms, back at %.3f\n", mid, just, end);
}

// ---- 4. shut: silence, and the stream is still consumed -----------------------
static int16_t stream_ring[48000 * 2];
static uint64_t run_stream(int shut, int *nonzero, uint64_t *queued)
{
    audio_init();
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c; c.fmt = fmt(44100, 2, AX_S16);
    c.ring = (uint64_t)(uintptr_t)stream_ring; c.ring_bytes = sizeof stream_ring;
    int h = ax_stream_create(&game, &c);
    unsigned fed = 0;
    *nonzero = 0;
    for (int at = 0; at < 96000; at += 480) {
        int16_t chunk[441 * 2];
        for (int k = 0; k < 441; k++) chunk[2 * k] = chunk[2 * k + 1] = (int16_t)(15000 * sin(2 * M_PI * 500 * (fed + (unsigned)k) / 44100.0));
        int64_t r = ax_stream_write(&game, h, chunk, sizeof chunk);
        CHECK(r == (int64_t)sizeof chunk, "the stream takes every write while shut (%lld)", (long long)r);
        fed += 441;
        if (shut && at == 9600) ax_owner_filter(&game, AX_FILTER_CLOSED, 100);
        audio_mix(out, 480);
        if (at >= 9600 + 4800 + 480) for (int i = 0; i < 960; i++) *nonzero += out[i] != 0;
    }
    struct pin_voice_state st;
    ax_voice_state(&game, h, &st);
    *queued = st.queued_bytes;
    struct ax_filter_info fi;
    ax_filter_info(&fi);
    if (shut) CHECK(fi.voices_closed == 1 && fi.voices_filtering == 0 && fi.owners_closed == 1, "shut: the voice computes nothing (%u closed, %u filtering)", fi.voices_closed, fi.voices_filtering);
    return st.frames_played;
}
static void test_closed(void)
{
    int nz_open, nz_shut;
    uint64_t q_open, q_shut;
    uint64_t played_open = run_stream(0, &nz_open, &q_open), played_shut = run_stream(1, &nz_shut, &q_shut);
    CHECK(nz_shut == 0, "shut is exact silence (%d non-zero samples)", nz_shut);
    CHECK(nz_open > 100000, "(the same stream is audible when open: %d)", nz_open);
    CHECK(played_open == played_shut && q_open == q_shut, "a shut stream is consumed exactly as an open one: %llu / %llu frames, %llu / %llu bytes queued",
          (unsigned long long)played_shut, (unsigned long long)played_open, (unsigned long long)q_shut, (unsigned long long)q_open);
    printf("  shut: 0 non-zero samples in 1.7 s; stream consumed %llu frames (open: %llu), %llu bytes left queued (open: %llu)\n",
           (unsigned long long)played_shut, (unsigned long long)played_open, (unsigned long long)q_shut, (unsigned long long)q_open);
}

// ---- 5. long runs: bounded, and silence in is silence out ---------------------
static int16_t noise_loud[48000 * 2];
static void test_long(void)
{
    // the filter alone: full-scale square waves and noise beyond the input
    // clamp, at every cutoff, sweeping; the 32-bit states stay well inside
    // their range and the output stays bounded
    rnd_state = 99;
    int32_t top = 0;
    int over = 0;
    for (int pass = 0; pass < 3; pass++) {
        struct ax_flt f;
        flt_snap(&f, 0, FLT_GAIN_ONE);
        for (int i = 0; i < 1500000; i++) {
            if (i % 50000 == 0) flt_target(&f, pass == 2 ? (int32_t)(rnd() % (FLT_POS_MAX - 255)) : (i / 50000 % 2 ? 0 : FLT_POS_MAX - 256), FLT_GAIN_ONE, 100 + rnd() % 40000);
            int per = 1 + (int)(i / 1000 % 600);
            int32_t l = pass == 0 ? ((i / per) & 1 ? 80000 : -80000) : (int32_t)(rnd() % 131071) - 65535, r = (rnd() & 1) ? 65535 : -65535;
            flt_frame(&f, &l, &r);
            if (abs(l) > 2 * FLT_IN_MAX || abs(r) > 2 * FLT_IN_MAX) over++;
            for (int c = 0; c < 2; c++) for (int s = 0; s < 2; s++) for (int k = 0; k < 2; k++) {
                int32_t m = abs(f.s[c][s][k]);
                if (m > top) top = m;
            }
        }
    }
    CHECK(top < (1 << 30), "filter state stays inside 32 bits with full-scale input at every cutoff (peak 2^%.2f of 2^31)", log2((double)top));
    CHECK(over == 0, "output bounded (%d frames beyond twice the input clamp)", over);
    // ten minutes through the mixer: loud noise, muffled, retargeted all the
    // time; then the noise stops and the output must reach exact silence
    audio_init();
    {   // noise with a spectrum like programme material: white through a one-pole at about 3 kHz, peak 15000
        static double x[48000 * 2];
        double y[2] = { 0, 0 }, top = 0;
        for (int pass = 0; pass < 2; pass++)                    // (twice round: the loop point is seamless)
            for (int i = 0; i < 48000 * 2; i++) { y[i & 1] += 0.33 * (((int)(rnd() % 20001) - 10000) - y[i & 1]); x[i] = y[i & 1]; }
        for (int i = 0; i < 48000 * 2; i++) if (fabs(x[i]) > top) top = fabs(x[i]);
        for (int i = 0; i < 48000 * 2; i++) noise_loud[i] = (int16_t)lrint(x[i] / top * 15000);
    }
    int h = loop_sound(&game, noise_loud, 48000, 48000, 2, 65536);
    int peak = 0;
    double t0 = now_s();
    for (int s = 0; s < 600; s++) {
        if (s % 7 == 3) ax_owner_filter(&game, (uint32_t)(s / 7 % 3), 50 + (uint32_t)(s * 37 % 900));
        if (s % 31 == 5) ax_filter_tune(60 + (uint32_t)(s * 13 % 7900), 64 + (uint32_t)(s * 7 % 4000));
        audio_mix(out, 48000);
        for (int i = 0; i < 96000; i++) if (abs(out[i]) > peak) peak = abs(out[i]);
    }
    double dt = now_s() - t0;
    ax_filter_tune(AX_FILTER_DEF_HZ, AX_FILTER_DEF_GAIN_Q12);
    // (a low-pass overshoots its input: the worst case for this one at rest is
    // 1.3 times below 5 kHz, rising to 2.2 times for white noise at the very
    // top of the sweep; it must stay bounded while the cutoff is thrown about)
    CHECK(peak <= 15000 * 1.6, "ten minutes of noise through moving filters: peak %d (input 15000)", peak);
    // the user's sequence at the default ramp, on the same noise
    ax_owner_filter(&game, AX_FILTER_OPEN, 5); audio_mix(out, 4800);
    int seqpeak = 0;
    for (int k = 0; k < 4; k++) {
        static const int seq[] = { AX_FILTER_MUFFLED, AX_FILTER_CLOSED, AX_FILTER_MUFFLED, AX_FILTER_OPEN };
        ax_owner_filter(&game, (uint32_t)seq[k], 0);
        audio_mix(out, 24000);
        for (int i = 0; i < 48000; i++) if (abs(out[i]) > seqpeak) seqpeak = abs(out[i]);
    }
    CHECK(seqpeak <= 15000 * 1.3, "noise through open -> muffled -> shut -> muffled -> open at 300 ms: peak %d (input 15000)", seqpeak);
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 5);
    audio_mix(out, 48000);
    ax_voice_ctl(&game, h, PIN_VOICE_OP_STOP, 0, 5);          // the source ends: the mixer has nothing to add
    audio_mix(out, 48000);
    int late = 0;
    for (int i = 2 * 2400; i < 96000; i++) late += out[i] != 0;
    CHECK(late == 0, "after the sound stops the output is exact silence (%d non-zero samples after 50 ms)", late);
    // and inside the filter: silence in reaches exact silence out, at the lowest cutoff too
    int worst = 0;
    for (int hz = 40; hz <= 300; hz += 260) {
        struct ax_flt f;
        flt_snap(&f, flt_pos_of_hz((uint32_t)hz), FLT_GAIN_ONE);
        int lastnz = -1;
        for (int i = 0; i < 96000; i++) {
            int32_t l = i < 24000 ? (int32_t)(rnd() % 60001) - 30000 : 0, r = i < 24000 ? 30000 : 0;
            flt_frame(&f, &l, &r);
            if (i >= 24000 && (l || r)) lastnz = i - 24000;
        }
        if (lastnz > worst) worst = lastnz;
        CHECK(lastnz < 48000, "cutoff %d Hz: silence %d frames after the input stops", hz, lastnz);
    }
    printf("  long run: 600 s of noise in %.2f s, peak %d (input 15000; %d in the default sequence); filter state peak 2^%.2f of 2^31; exact silence at most %.0f ms after the input stops (40 Hz cutoff)\n",
           dt, peak, seqpeak, log2((double)top), worst / 48.0);
}

// ---- 6. exemption, new voices, exit, hold --------------------------------------
static void test_policy(void)
{
    // media programs: a media session (the policy hook) or the explicit flag
    for (int how = 0; how < 2; how++) {
        const void *who = how ? (const void *)&other : (const void *)&media_game;
        audio_init();
        loop_sound(who, sine(0, 1000, 15000), SINE_FRAMES, 48000, 1, 65536);
        if (how) CHECK(ax_owner_filter_exempt(who, 1) == 0, "exempt flag");
        audio_mix(ref, 9600);
        audio_init();
        loop_sound(who, sine(0, 1000, 15000), SINE_FRAMES, 48000, 1, 65536);
        if (how) ax_owner_filter_exempt(who, 1);
        CHECK(ax_owner_filter(who, AX_FILTER_MUFFLED, 5) == 0 && ax_owner_filter_mode(who) == AX_FILTER_OPEN, "muffling an exempt program succeeds and does nothing");
        audio_mix(out, 4800);
        CHECK(ax_owner_filter(who, AX_FILTER_CLOSED, 5) == 0 && ax_owner_filter_mode(who) == AX_FILTER_OPEN, "nor is it shut");
        audio_mix(out + 9600, 4800);
        CHECK(!memcmp(out, ref, 9600 * 4), "an exempt program's audio is bit-exact (%s)", how ? "flag" : "media session");
        if (how) {
            ax_owner_filter_exempt(who, 0);
            CHECK(ax_owner_filter(who, AX_FILTER_MUFFLED, 5) == 0 && ax_owner_filter_mode(who) == AX_FILTER_MUFFLED, "the flag cleared: it can be muffled again");
        }
    }
    // a program muffled, then flagged exempt: it opens
    audio_init();
    loop_sound(&other, sine(0, 1000, 15000), SINE_FRAMES, 48000, 1, 65536);
    ax_owner_filter(&other, AX_FILTER_MUFFLED, 5); audio_mix(out, 4800);
    ax_owner_filter_exempt(&other, 1); audio_mix(out, 24000);
    CHECK(fabs(amp_of(out + 2 * 19200, 4800, 1000) - 15000) < 2, "flagged exempt while muffled: open again");
    ax_owner_filter_exempt(&other, 0);
    // arguments
    CHECK(ax_owner_filter(0, AX_FILTER_MUFFLED, 5) == PIN_E_INVAL && ax_owner_filter(&game, 3, 5) == PIN_E_INVAL &&
          ax_owner_filter(&game, AX_FILTER_OPEN, 60001) == PIN_E_INVAL, "bad arguments are refused");
    // a voice started while its program is muffled is muffled from its first sample
    audio_init();
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 5);
    audio_mix(out, 4800);
    loop_sound(&game, sine(0, 2000, 20000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 4800);
    int peak = 0;
    for (int i = 0; i < 9600; i++) if (abs(out[i]) > peak) peak = abs(out[i]);
    // (its onset is a transient, and that part of it below 300 Hz passes: about -30 dB)
    CHECK(peak < 1000, "a sound started under the muffle never plays unfiltered (peak %d of 20000 at 2 kHz)", peak);
    int early = peak;
    // ... and one started half way through a ramp starts where the ramp is
    audio_init();
    loop_sound(&game, sine(0, 100, 20000), SINE_FRAMES, 48000, 1, 65536);
    ax_owner_filter(&game, AX_FILTER_CLOSED, 400); audio_mix(out, 9600);     // half way to shut
    loop_sound(&game, sine(1, 3000, 20000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 480);
    double hi = amp_of(out, 480, 3000);
    CHECK(hi < 200, "a sound started half way down a ramp joins it there (3 kHz at %.0f of 20000)", hi);
    // the program exits in the middle of a ramp: no step, and the next program in its slot starts open
    audio_init();
    loop_sound(&game, sine(0, 220, 20000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 4800);
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 300); audio_mix(out + 9600, 4800);
    ax_owner_gone(&game);
    audio_mix(out + 19200, 4800);
    int step = max_step(out, 14400, 0);
    CHECK(step <= 580, "exit in mid-ramp: the 5 ms tail has no step (%d)", step);
    CHECK(ax_owner_filter_mode(&game) == AX_FILTER_OPEN, "the program's filter went with it");
    loop_sound(&game, sine(0, 2000, 20000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 4800);
    CHECK(fabs(amp_of(out, 4800, 2000) - 20000) < 2, "the next program in the same slot is not muffled");
    // suspend in RAM and resume: the program's target stays, its voices restart at it
    audio_init();
    loop_sound(&game, sine(0, 100, 20000), SINE_FRAMES, 48000, 1, 65536);
    ax_owner_filter(&game, AX_FILTER_MUFFLED, 5); audio_mix(out, 9600);
    ax_owner_hold(&game, 1); audio_mix(out, 48000);
    ax_owner_hold(&game, 0); audio_mix(out, 9600);
    double held = amp_of(out + 2 * 4800, 4800, 100) / 20000.0;
    CHECK(fabs(held - 0.5) < 0.01 && max_step(out, 9600, 0) <= 140, "held and released: still muffled (gain %.3f), no step (%d)", held, max_step(out, 9600, 0));
    ax_owner_filter(&game, AX_FILTER_OPEN, 5);
    printf("  policy: exempt programs bit-exact; a 2 kHz sound started under the muffle peaks at %d of 20000; exit in mid-ramp largest step %d\n", early, step);
}

// ---- 7. the real refill: the mini-dash over a game ----------------------------
// The DMA period refill (a pump every 4 ms, 32 ms lead, streams mixed 16 ms
// ahead by late_mix): an emulator's paced PCM stream (audio_open) and a
// kernel-mixed music loop, as the mini-dash opens and closes over them.
static unsigned pos;
static int16_t hw[48000 * 2 * 12];
static int nhw;
static void play(int n)
{
    const uint32_t *ring = host_hda_ring();
    for (int i = 0; i < n; i++) {
        if ((pos + (unsigned)i) % HDA_SEG_FRAMES == 0) { host_hda_pos = (pos + (unsigned)i) % HDA_RING_FRAMES; audio_pump(); }
        unsigned j = (pos + (unsigned)i) % HDA_RING_FRAMES;
        if (nhw < (int)(sizeof hw / 4)) { hw[2 * nhw] = (int16_t)(ring[2 * j] >> 12); hw[2 * nhw + 1] = (int16_t)(ring[2 * j + 1] >> 12); nhw++; }
    }
    pos += (unsigned)n;
    host_hda_pos = pos % HDA_RING_FRAMES;
    audio_pump();
}
static void test_minidash(void)
{
    for (int live = 0; live < 2; live++) {
        host_hda_pos = 0; pos = 0; nhw = 0;
        audio_init();
        audio_lead = AUDIO_LEAD_IRQ_FRAMES;
        audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
        audio_pump();
        int id = audio_stream_open(48000, 2);
        audio_stream_set_paced(id, 4800, "emulator");
        audio_stream_set_filter_owner(id, &game);
        loop_sound(&game, sine(0, 100, 8000), SINE_FRAMES, 48000, 1, 65536);     // "music" the kernel keeps playing
        unsigned fed = 0;
        int opened_at = 0, closed_at = 0;
        for (int frame = 0; frame < 300; frame++) {                              // 5 s of 60 Hz frames
            int open = frame >= 90 && frame < 180;                               // the mini-dash: 1.5 s .. 3 s
            if (frame == 90) { opened_at = nhw; CHECK((live ? ax_owner_filter(&game, AX_FILTER_MUFFLED, 0) : ax_owner_filter_paused(&game, 0)) == 0, "open"); }
            if (frame == 180) { closed_at = nhw; CHECK(ax_owner_filter(&game, AX_FILTER_OPEN, 0) == 0, "close"); }
            if (!open || live) {                                                 // a stopped game writes nothing
                int16_t chunk[800 * 2];
                for (int k = 0; k < 800; k++) chunk[2 * k] = chunk[2 * k + 1] = (int16_t)(12000 * sin(2 * M_PI * 330 * (fed + (unsigned)k) / 48000.0));
                fed += (unsigned)audio_stream_write(id, chunk, 800);
            }
            play(800);
        }
        // steps: the two tones alone move at most 2*pi*(330*12000 + 100*8000)/48000 = 623 a sample
        int s_open = max_step(hw + 2 * opened_at, 48 * 400, 0), s_mid = max_step(hw + 2 * (opened_at + 48 * 400), closed_at - opened_at - 48 * 400, 0);
        int s_close = max_step(hw + 2 * closed_at, 48 * 600, 0);
        double music = amp_of(hw + 2 * (closed_at - 14400), 9600, 100), emu = amp_of(hw + 2 * (closed_at - 14400), 9600, 330);
        double after = amp_of(hw + 2 * (nhw - 14400), 9600, 330);
        CHECK(s_open <= 640, "%s: the mini-dash opens with no step (largest %d)", live ? "live" : "stopped", s_open);
        CHECK(s_mid <= 640, "%s: none while it is open (%d)", live ? "live" : "stopped", s_mid);
        CHECK(fabs(music - 4000) < 60, "%s: music the kernel plays goes on at half level, 100 Hz (%.0f of 8000)", live ? "live" : "stopped", music);
        CHECK(fabs(after - 12000) < 30, "%s: afterwards the stream is back at full level (%.0f)", live ? "live" : "stopped", after);
        if (live) {
            CHECK(fabs(emu - 12000 * 0.5 * pow(10, butter4_db(300, 330) / 20)) < 80, "live: its stream goes on, muffled (%.0f)", emu);
            CHECK(s_close <= 640, "live: it opens up with no step (%d)", s_close);
        } else {
            CHECK(emu < 2, "stopped: its stream swept shut before it ran out (%.1f)", emu);
            // it restarts from silence: without the filter that is a step of the
            // tone's value; with it the restart is low-passed and opens over the ramp
            CHECK(s_close <= 1300, "stopped: the stream comes back without a hard edge (%d)", s_close);
        }
        printf("  mini-dash, %s game: largest step %d opening, %d while open, %d closing (tones alone: 623); under it music %.0f of 8000, stream %.0f of 12000\n",
               live ? "live" : "stopped", s_open, s_mid, s_close, music, emu);
    }
}

// ---- 8. cost -------------------------------------------------------------------
static void test_cost(void)
{
    // the filter alone
    struct ax_flt f;
    flt_snap(&f, flt_pos_of_hz(300), FLT_GAIN_ONE / 2);
    rnd_state = 5;
    static int32_t in[96000];
    for (int i = 0; i < 96000; i++) in[i] = (int32_t)(rnd() % 60001) - 30000;
    volatile int32_t sink = 0;
    double best = 1e9;
    for (int rep = 0; rep < 7; rep++) {
        double t0 = now_s();
        for (int pass = 0; pass < 40; pass++)
            for (int i = 0; i < 48000; i++) { int32_t l = in[2 * i], r = in[2 * i + 1]; flt_frame(&f, &l, &r); sink += l ^ r; }
        double dt = (now_s() - t0) / (40.0 * 48000);
        if (dt < best) best = dt;
    }
    // through the mixer: N looping voices open, then muffled (48 kHz mono, plain path)
    printf("  cost on this host: the filter alone %.1f ns per stereo frame (%.3f %% of a core per muffled voice)\n", best * 1e9, best * 48000 * 100);
    for (int nv = 8; nv <= 32; nv *= 4) {
        double t[2];
        for (int m = 0; m < 2; m++) {
            audio_init();
            for (int k = 0; k < nv; k++) loop_sound(&game, sine(k % 8, 100 + 50 * (k % 8), 800), SINE_FRAMES, 48000, 1, 65536);
            if (m) ax_owner_filter(&game, AX_FILTER_MUFFLED, 5);
            audio_mix(out, 4800);
            t[m] = 1e9;
            for (int rep = 0; rep < 5; rep++) {
                double t0 = now_s();
                audio_mix(out, 48000 * 4);
                double dt = (now_s() - t0) / 4;
                if (dt < t[m]) t[m] = dt;
            }
        }
        printf("  cost on this host: %2d voices: %.2f %% of a core open, %.2f %% muffled (+%.1f ns per voice-frame)\n",
               nv, t[0] * 100, t[1] * 100, (t[1] - t[0]) / 48000 / nv * 1e9);
    }
    struct ax_filter_info fi;
    ax_filter_info(&fi);
    CHECK(fi.frames >= 48000ull * 4 * 5 * 32 && fi.calls > 0, "the counter saw the muffled voices (%llu voice-frames)", (unsigned long long)fi.frames);
}

// ---- previews: something to listen to ------------------------------------------
static void put_wav(const char *dir, const char *name, const int16_t *pcm, int frames)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *fp = fopen(path, "wb");
    if (!fp) { CHECK(0, "cannot write %s", path); return; }
    uint32_t bytes = (uint32_t)frames * 4, v32;
    uint16_t v16;
    fwrite("RIFF", 1, 4, fp); v32 = 36 + bytes; fwrite(&v32, 4, 1, fp);
    fwrite("WAVEfmt ", 1, 8, fp); v32 = 16; fwrite(&v32, 4, 1, fp);
    v16 = 1; fwrite(&v16, 2, 1, fp); v16 = 2; fwrite(&v16, 2, 1, fp);
    v32 = 48000; fwrite(&v32, 4, 1, fp); v32 = 48000 * 4; fwrite(&v32, 4, 1, fp);
    v16 = 4; fwrite(&v16, 2, 1, fp); v16 = 16; fwrite(&v16, 2, 1, fp);
    fwrite("data", 1, 4, fp); fwrite(&bytes, 4, 1, fp);
    fwrite(pcm, 4, (size_t)frames, fp);
    fclose(fp);
    printf("  wrote %s (%.1f s)\n", path, frames / 48000.0);
}

// An original 4-bar loop at 124 BPM, synthesised here: kick on every beat,
// clap on 2 and 4, off-beat hats, a bass line and a four-chord pad.
#define SONG_BEAT 23226                             // frames: 60 / 124 s
#define SONG_LEN  (SONG_BEAT * 16)
static int16_t song[SONG_LEN * 2];
static void make_song(void)
{
    static double mix[SONG_LEN][2];
    static const double roots[4] = { 55.0, 43.65, 65.41, 49.0 };              // A1 F1 C2 G1
    static const int chord[4][3] = { { 0, 3, 7 }, { 0, 4, 7 }, { 0, 4, 7 }, { 0, 4, 7 } };
    rnd_state = 2026;
    for (int i = 0; i < SONG_LEN; i++) {
        int beat = i / SONG_BEAT, bar = beat / 4;
        double t = (i % SONG_BEAT) / 48000.0, l = 0, r = 0;
        double kick = sin(2 * M_PI * (48 * t + 60 * (1 - exp(-t * 28)) / 28)) * exp(-t * 7) * 0.9;
        l += kick; r += kick;
        if (beat % 2 == 1) { double n = ((int)(rnd() % 2001) - 1000) / 1000.0 * exp(-t * 22) * 0.35; l += n; r += n * 0.9; }
        double th = fmod(t + (double)SONG_BEAT / 96000.0, (double)SONG_BEAT / 96000.0);   // hats on the eighths
        double hat = ((int)(rnd() % 2001) - 1000) / 1000.0 * exp(-th * 90) * ((i % SONG_BEAT) > SONG_BEAT / 2 ? 0.22 : 0.10);
        l += hat * 0.7; r += hat;
        double tb = fmod(t, (double)SONG_BEAT / 96000.0), root = roots[bar] * ((beat % 4 == 3 && (i % SONG_BEAT) > SONG_BEAT / 2) ? 1.5 : 1.0);
        double ph = 2 * M_PI * root * 2 * (i / 48000.0);
        double bass = (sin(ph) + 0.4 * sin(2 * ph) + 0.2 * sin(3 * ph)) * (1 - exp(-tb * 300)) * exp(-tb * 5) * 0.45 * (1 - 0.6 * exp(-t * 9));
        l += bass; r += bass;
        double tc = (i % (SONG_BEAT * 4)) / 48000.0, env = (1 - exp(-tc * 6)) * 0.11 * (1 - 0.5 * exp(-t * 9));
        for (int k = 0; k < 3; k++) {
            double f = roots[bar] * 8 * pow(2, chord[bar][k] / 12.0), a = 0, b = 0;
            for (int h = 1; h <= 9; h += 1) { a += sin(2 * M_PI * f * h * 1.003 * (i / 48000.0)) / h; b += sin(2 * M_PI * f * h * 0.997 * (i / 48000.0) + k) / h; }
            l += a * env; r += b * env;
        }
        double lead = sin(2 * M_PI * roots[bar] * 16 * pow(2, ((beat * 5) % 12 > 6 ? 7 : 12) / 12.0) * (i / 48000.0)) * exp(-th * 14) * 0.10;
        l += lead * 0.6; r += lead;
        mix[i][0] = l; mix[i][1] = r;
    }
    double peak = 0;
    for (int i = 0; i < SONG_LEN; i++) for (int c = 0; c < 2; c++) if (fabs(mix[i][c]) > peak) peak = fabs(mix[i][c]);
    for (int i = 0; i < SONG_LEN; i++) for (int c = 0; c < 2; c++) song[2 * i + c] = (int16_t)lrint(mix[i][c] / peak * 26000);
}
static void previews(const char *dir)
{
    make_song();
    static int16_t pcm[48000 * 2 * 20];
    // 1. the user's sequence on a game that keeps playing: a PCM stream it feeds
    //    (the emulator case), through the real mixer.
    static const struct { double at; int mode; uint32_t ramp; } plan[] = {
        { 3.0, AX_FILTER_MUFFLED, 0 }, { 7.0, AX_FILTER_CLOSED, 0 }, { 9.5, AX_FILTER_MUFFLED, 0 }, { 13.0, AX_FILTER_OPEN, 0 },
    };
    for (int filtered = 0; filtered < 2; filtered++) {
        audio_init();
        static int16_t ring[9600 * 2];
        struct pin_stream_cfg c = { 0 };
        c.size = sizeof c; c.fmt = fmt(48000, 2, AX_S16);
        c.ring = (uint64_t)(uintptr_t)ring; c.ring_bytes = sizeof ring;
        int h = ax_stream_create(&game, &c);
        unsigned fed = 0;
        int step = 0;
        for (int at = 0; at < 48000 * 17; at += 480) {
            int16_t chunk[480 * 2];
            for (int k = 0; k < 480; k++) { unsigned j = (fed + (unsigned)k) % SONG_LEN; chunk[2 * k] = song[2 * j]; chunk[2 * k + 1] = song[2 * j + 1]; }
            int64_t r = ax_stream_write(&game, h, chunk, sizeof chunk);
            if (r > 0) fed += (unsigned)(r / 4);
            if (filtered && step < 4 && at >= (int)(plan[step].at * 48000)) { ax_owner_filter(&game, (uint32_t)plan[step].mode, plan[step].ramp); step++; }
            audio_mix(pcm + 2 * at, 480);
        }
        put_wav(dir, filtered ? "muffle_open-muffled-closed-muffled-open.wav" : "muffle_reference_unfiltered.wav", pcm, 48000 * 17);
    }
    // 2. the same with slow 1 s ramps, to hear the sweep itself
    {
        audio_init();
        loop_sound(&game, song, SONG_LEN, 48000, 2, 65536);
        int n = 0;
        static const int seq[] = { AX_FILTER_MUFFLED, AX_FILTER_CLOSED, AX_FILTER_MUFFLED, AX_FILTER_OPEN };
        audio_mix(pcm, 48000 * 2); n = 48000 * 2;
        for (int k = 0; k < 4; k++) { ax_owner_filter(&game, (uint32_t)seq[k], 1000); audio_mix(pcm + 2 * n, 48000 * 3); n += 48000 * 3; }
        put_wav(dir, "muffle_slow_1s_ramps.wav", pcm, n);
    }
    // 3. the candidates for the tunables, 4 s each: 150 / 300 / 600 Hz at -6 dB, then 300 Hz at -3 / -12 dB
    {
        static const struct { uint32_t hz, q12; } tune[] = { { 150, 2053 }, { 300, 2053 }, { 600, 2053 }, { 300, 2896 }, { 300, 1029 } };
        audio_init();
        loop_sound(&game, song, SONG_LEN, 48000, 2, 65536);
        ax_owner_filter(&game, AX_FILTER_MUFFLED, 5);
        int n = 0;
        for (int k = 0; k < 5; k++) { ax_filter_tune(tune[k].hz, tune[k].q12); audio_mix(pcm + 2 * n, 48000 * 4); n += 48000 * 4; }
        ax_filter_tune(AX_FILTER_DEF_HZ, AX_FILTER_DEF_GAIN_Q12);
        put_wav(dir, "muffle_tuning_150-300-600Hz_then_-3_-12dB.wav", pcm, n);
    }
    // 4. the mini-dash over a stopped game, through the real refill: the game's
    //    PCM stream (it stops being fed) and a music loop the kernel keeps playing
    {
        host_hda_pos = 0; pos = 0; nhw = 0;
        audio_init();
        audio_lead = AUDIO_LEAD_IRQ_FRAMES;
        audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
        audio_pump();
        int id = audio_stream_open(48000, 2);
        audio_stream_set_paced(id, 4800, "emulator");
        audio_stream_set_filter_owner(id, &game);
        static int16_t pad[SINE_FRAMES * 20];
        for (int i = 0; i < SINE_FRAMES * 20; i++) pad[i] = (int16_t)(3500 * (sin(2 * M_PI * 110 * i / 48000.0) + 0.5 * sin(2 * M_PI * 220 * i / 48000.0) + 0.4 * sin(2 * M_PI * 1320 * i / 48000.0) * (0.5 + 0.5 * sin(2 * M_PI * 2 * i / 48000.0))));
        loop_sound(&game, pad, SINE_FRAMES * 20, 48000, 1, 65536);
        unsigned fed = 0;
        for (int frame = 0; frame < 600; frame++) {
            int open = (frame >= 150 && frame < 300) || (frame >= 420 && frame < 480);
            if (frame == 150 || frame == 420) ax_owner_filter_paused(&game, 0);
            if (frame == 300 || frame == 480) ax_owner_filter(&game, AX_FILTER_OPEN, 0);
            if (!open) {
                int16_t chunk[800 * 2];
                for (int k = 0; k < 800; k++) { unsigned j = (fed + (unsigned)k) % SONG_LEN; chunk[2 * k] = (int16_t)(song[2 * j] * 3 / 4); chunk[2 * k + 1] = (int16_t)(song[2 * j + 1] * 3 / 4); }
                fed += (unsigned)audio_stream_write(id, chunk, 800);
            }
            play(800);
        }
        put_wav(dir, "muffle_minidash_over_stopped_game.wav", hw, nhw);
    }
}

// ---- the OS volume of one program (ax_owner_volume; volume keys, volkeys.c) ----
static void test_os_volume(void)
{
    audio_init();
    loop_sound(&game, sine(0, 1000, 16000), SINE_FRAMES, 48000, 1, 65536);
    loop_sound(&other, sine(1, 500, 8000), SINE_FRAMES, 48000, 1, 65536);
    audio_mix(out, 4800);
    CHECK(fabs(amp_of(out, 4800, 1000) - 16000) < 20 && ax_owner_volume_get(&game) == 65536, "unity until set (%.0f)", amp_of(out, 4800, 1000));
    // Changing Media does not scale the simultaneous 1 kHz game.
    ax_media_owner(&other, 1);
    ax_media_volume(32768);
    audio_mix(out, 4800);
    CHECK(fabs(amp_of(out + 2 * 2400, 2400, 500) - 4000) < 20 &&
          fabs(amp_of(out + 2 * 2400, 2400, 1000) - 16000) < 20, "only Media at half volume");
    ax_media_owner(&game, 1);
    CHECK(ax_owner_volume_get(&game) == 32768, "new player inherits the Media level");
    ax_media_volume(0);
    CHECK(!ax_owner_volume_get(&game) && !ax_owner_volume_get(&other), "Media mute is shared");
    ax_media_owner(&game, 0);
    ax_media_owner(&other, 0);
    audio_mix(out, 4800);
    CHECK(ax_owner_volume_get(&game) == 65536, "unregistering a session restores ordinary gain");
    ax_media_volume(65536);
    CHECK(ax_owner_volume(&game, 16384, 20) == 0 && ax_owner_volume_get(&game) == 16384, "set a quarter");
    audio_mix(out, 9600);
    int step = max_step(out, 4800, 0);
    CHECK(step <= 2700, "the change ramps: no step (largest %d; the tones alone move up to 2618)", step);
    CHECK(fabs(amp_of(out + 2 * 4800, 4800, 1000) - 4000) < 20, "the program at a quarter (%.0f)", amp_of(out + 2 * 4800, 4800, 1000));
    CHECK(fabs(amp_of(out + 2 * 4800, 4800, 500) - 8000) < 20, "another program untouched (%.0f)", amp_of(out + 2 * 4800, 4800, 500));
    ax_owner_volume(&game, 0, 20); audio_mix(out, 4800);
    CHECK(amp_of(out + 2 * 2400, 2400, 1000) < 2 && fabs(amp_of(out + 2 * 2400, 2400, 500) - 8000) < 20, "muted: silent, the other still plays");
    CHECK(ax_owner_streaming(&game) == 1, "a muted looping sound still counts as playing");
    // a voice it starts later and a kernel stream it feeds (audio_open) follow its volume
    ax_owner_volume(&game, 32768, 5);
    loop_sound(&game, sine(2, 2000, 10000), SINE_FRAMES, 48000, 1, 65536);
    int id = audio_stream_open(48000, 2);
    audio_stream_set_filter_owner(id, &game);
    int16_t chunk[4800 * 2];
    for (int k = 0; k < 4800; k++) chunk[2 * k] = chunk[2 * k + 1] = (int16_t)lrint(12000 * sin(2 * M_PI * 3000 * k / 48000.0));
    audio_stream_write(id, chunk, 4800);
    audio_mix(out, 4800);
    CHECK(fabs(amp_of(out + 2 * 960, 2400, 2000) - 5000) < 30, "a new voice starts at the program's volume (%.0f)", amp_of(out + 2 * 960, 2400, 2000));
    CHECK(fabs(amp_of(out + 2 * 960, 2400, 3000) - 6000) < 60, "its kernel stream too (%.0f)", amp_of(out + 2 * 960, 2400, 3000));
    // what counts as playing: streams and loops, not one-shots
    audio_init();
    CHECK(ax_owner_streaming(&game) == 0, "nothing: not playing");
    struct pin_audio_fmt f = fmt(48000, 1, AX_S16);
    int snd = ax_sound_load(&game, sine(3, 1000, 1000), SINE_FRAMES * 2, &f);
    struct pin_voice_cfg c = { 0 }; c.size = sizeof c; c.volume = 65536;
    CHECK(snd >= 0 && ax_play(&game, snd, &c) >= 0 && ax_owner_streaming(&game) == 0, "a one-shot sound (a click) does not count");
    id = audio_stream_open(48000, 2);
    audio_stream_set_filter_owner(id, &game);
    audio_stream_write(id, chunk, 4800);
    audio_mix(out, 480);
    CHECK(ax_owner_streaming(&game) == 1, "a kernel stream it feeds does");
    // gone: the next program in its slot starts at unity; unity frees the entry
    ax_owner_volume(&game, 100, 5);
    ax_owner_gone(&game);
    CHECK(ax_owner_volume_get(&game) == 65536, "unity again after the program is gone");
    for (int i = 0; i < 40; i++) CHECK(ax_owner_volume(&sine_pcm[0][i], 30000, 5) == 0 && ax_owner_volume(&sine_pcm[0][i], 65536, 5) == 0, "unity frees its entry (%d)", i);
    CHECK(ax_owner_volume(0, 1, 5) == PIN_E_INVAL, "no owner: refused");
    printf("  os volume: ramped, per program, new voices and kernel streams follow, mute silent, one-shots not playing\n");
}

int main(int argc, char **argv)
{
    test_bypass();
    test_response();
    test_ramps();
    test_closed();
    test_long();
    test_policy();
    test_minidash();
    test_cost();
    test_os_volume();
    if (argc > 1) previews(argv[1]);
    printf(fails ? "filter_test: %d FAILED\n" : "filter_test: all passed\n", fails);
    return fails != 0;
}
