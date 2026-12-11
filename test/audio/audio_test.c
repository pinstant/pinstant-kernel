// Host test for the kernel mixer (src/kernel/audio.c) and the IEC958
// encoding (src/kernel/hdmi_audio.c, HOST build). Build + run:
//   test/audio/build.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "../../src/kernel/audio.h"
#include "../../src/kernel/hdmi_audio.h"
#include "../../src/kernel/uisnd.h"

extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int parity_ok(uint32_t w) { return (__builtin_popcount(w & 0xFFFFFFF0u) & 1) == 0; }

static void test_iec958(void)
{
    // Channel status bits 0..39 = bytes 04 82 00 02 02 (LSB first).
    const unsigned char cs[5] = { 0x04, 0x82, 0x00, 0x02, 0x02 };
    for (unsigned f = 0; f < 192; f++)
        for (int r = 0; r < 2; r++) {
            int16_t s = (int16_t)(f * 331 - 20000);
            uint32_t w = hda_subframe(s, f, r);
            CHECK(parity_ok(w), "parity f=%u r=%d w=%08x", f, r, w);
            CHECK(((w >> 12) & 0xffff) == (uint16_t)s, "sample bits f=%u", f);
            CHECK((w & 0xf) == (r ? 0x4u : f == 0 ? 0x8u : 0x2u), "preamble f=%u r=%d", f, r);
            int c = f < 40 ? (cs[f >> 3] >> (f & 7)) & 1 : 0;
            CHECK((int)((w >> 30) & 1) == c, "C bit f=%u", f);
            CHECK(((w >> 28) & 1) == 0, "validity f=%u", f);
        }
    // 48 kHz code in byte 3 (bits 24-27 = 0010), 16-bit in byte 4 (bit 33).
    CHECK((hda_subframe(0, 25, 0) >> 30) & 1, "fs bit 25");
    CHECK((hda_subframe(0, 33, 0) >> 30) & 1, "wordlen bit 33");
    CHECK(!((hda_subframe(0, 24, 0) >> 30) & 1), "fs bit 24");
}

static double freq_of(const int16_t *lr, int n, int ch)
{
    int zc = 0;
    for (int i = 1; i < n; i++) if ((lr[2 * (i - 1) + ch] < 0) != (lr[2 * i + ch] < 0)) zc++;
    return zc * 48000.0 / 2 / n;
}

static void test_resample(void)
{
    // 1 kHz sine at 11025, 22050, 44100, 48000 Hz -> 1 kHz at 48 kHz.
    static const uint32_t rates[] = { 11025, 22050, 44100, 48000, 32000 };
    for (unsigned k = 0; k < sizeof rates / sizeof rates[0]; k++) {
        uint32_t r = rates[k];
        int id = audio_stream_open(r, 1);
        CHECK(id >= 0, "open %u", r);
        int16_t src[8000];
        for (int i = 0; i < 8000; i++) src[i] = (int16_t)(20000 * sin(2 * M_PI * 1000.0 * i / r));
        CHECK(audio_stream_write(id, src, 8000) == 8000, "write");
        int n = (int)(7000.0 * 48000 / r);
        if (n > 24000) n = 24000;
        int16_t *out = malloc((size_t)n * 4);
        audio_mix(out, (uint32_t)n);
        double f = freq_of(out + 400, n - 800, 0);
        CHECK(fabs(f - 1000) < 15, "rate %u -> %.1f Hz", r, f);
        int peak = 0;
        for (int i = 400; i < n - 400; i++) if (abs(out[2 * i]) > peak) peak = abs(out[2 * i]);
        // Sinc reconstruction can overshoot rounded source samples by a few
        // integer units; keep the gain check within 0.05 percent.
        CHECK(peak > 19000 && peak <= 20010, "rate %u peak %d", r, peak);
        CHECK(out[2 * 1000] == out[2 * 1000 + 1], "mono -> both");
        int left = audio_stream_queued(id);
        CHECK(left >= 0 && left < 8000, "consumed (%d left)", left);
        audio_stream_close(id);
        free(out);
    }
}

static void test_pan_volume_clip(void)
{
    int id = audio_stream_open(48000, 2);
    int16_t src[200];
    for (int i = 0; i < 100; i++) { src[2 * i] = 10000; src[2 * i + 1] = 10000; }
    audio_stream_write(id, src, 100);
    audio_set_volume(id, 128, 127);              // half volume, hard right
    int16_t out[200];
    audio_mix(out, 100);
    CHECK(abs(out[100] - 0) <= 80 && abs(out[101] - 5000) <= 2, "pan L=%d R=%d", out[100], out[101]);
    audio_stream_close(id);
    // Starved stream gives silence, not garbage.
    id = audio_stream_open(48000, 2);
    audio_mix(out, 100);
    int nz = 0;
    for (int i = 0; i < 200; i++) nz |= out[i];
    CHECK(!nz, "starved stream silent");
    // Clipping: two full-scale voices.
    int id2 = audio_stream_open(48000, 2);
    for (int i = 0; i < 100; i++) { src[2 * i] = 30000; src[2 * i + 1] = -30000; }
    audio_stream_write(id, src, 100);
    audio_stream_write(id2, src, 100);
    audio_mix(out, 100);
    CHECK(out[100] == 32767 && out[101] == -32768, "clip %d %d", out[100], out[101]);
    audio_stream_close(id); audio_stream_close(id2);
}

static void test_mute_ramp_and_tone(void)
{
    int t = audio_tone(1000, 100, 256);
    CHECK(t >= 0, "tone");
    int16_t out[4800 * 2];
    audio_mix(out, 4800);
    double f = freq_of(out + 600, 3600, 1);
    CHECK(fabs(f - 1000) < 15, "tone %.1f Hz", f);
    audio_mix(out, 16);
    CHECK(!audio_playing(t), "tone ended");
    audio_tone(1000, 200, 256);
    audio_mute(1);
    audio_mix(out, 480);                          // ramps down within 5 ms
    int peak = 0;
    for (int i = 300; i < 480; i++) if (abs(out[2 * i]) > peak) peak = abs(out[2 * i]);
    CHECK(peak == 0, "muted after ramp (peak %d)", peak);
    int jump = 0;
    for (int i = 1; i < 300; i++) { int d = abs(out[2 * i] - out[2 * i - 2]); if (d > jump) jump = d; }
    CHECK(jump < 3000, "no click on mute (max step %d)", jump);
    audio_mute(0);
    audio_mix(out, 4800);
}

static void test_pump(void)
{
    // The pump keeps AUDIO_LEAD_FRAMES encoded ahead of the "DMA".
    host_hda_pos = 0;
    audio_tone(440, 1000, 128);
    audio_pump();
    const uint32_t *ring = host_hda_ring();
    int nonsilent = 0;
    for (int i = 64; i < AUDIO_LEAD_FRAMES; i++) if ((ring[2 * i] >> 12 & 0xffff) != 0) nonsilent++;
    CHECK(nonsilent > AUDIO_LEAD_FRAMES / 2, "lead filled (%d)", nonsilent);
    for (int i = 0; i < HDA_RING_FRAMES; i++) CHECK(parity_ok(ring[2 * i]) && parity_ok(ring[2 * i + 1]), "ring parity %d", i);
    host_hda_pos = 1000;
    audio_pump();
    host_hda_pos = 4000;
    audio_pump();
    host_hda_pos = 100;                           // wrapped
    audio_pump();
}

// The UI sound set: every sound renders, is quiet, starts and ends at ~0.
static void test_uisnd(void)
{
    static int16_t b[48000];
    for (int id = 0; id < UISND_COUNT; id++) {
        int n = uisnd_frames(id);
        CHECK(n > 0 && n <= 48000, "uisnd %d frames %d", id, n);
        uisnd_render(id, b);
        int peak = 0, nz = 0;
        for (int i = 0; i < n; i++) { int a = abs(b[i]); if (a > peak) peak = a; if (a > 100) nz++; }
        int lim = id == UISND_MOVE ? 8000 : id >= UISND_LAUNCH ? 20000 : 14000;   // -12 / -4 / -7 dBFS
        CHECK(peak > 1500 && peak < lim, "uisnd %d peak %d (limit %d)", id, peak, lim);
        CHECK(nz > n / 8, "uisnd %d mostly sound (%d of %d)", id, nz, n);
        CHECK(abs(b[0]) < 400 && abs(b[n - 1]) < 50, "uisnd %d no click: first %d last %d", id, b[0], b[n - 1]);
        int jump = 0;
        for (int i = 1; i < n; i++) { int d = abs(b[i] - b[i - 1]); if (d > jump) jump = d; }
        CHECK(jump < 6000, "uisnd %d smooth (max step %d)", id, jump);
    }
    CHECK(uisnd_frames(UISND_COUNT) == 0 && uisnd_frames(-1) == 0, "uisnd bad id");
}

static int ring_nonzero(const uint32_t *ring, int from, int to)
{
    int nz = 0;
    for (int i = from; i < to; i++) if ((ring[2 * (i % HDA_RING_FRAMES)] >> 12 & 0xffff) != 0) nz++;
    return nz;
}

// A UI sound (and a stream that was starved) starts ~2 ms after the DMA
// position, mixed into the already written lead, not AUDIO_LEAD_FRAMES later.
static void test_low_latency(void)
{
    host_hda_pos = 0;
    audio_init();
    audio_pump();                                         // 48 ms of silence ahead
    const uint32_t *ring = host_hda_ring();
    CHECK(ring_nonzero(ring, 0, AUDIO_LEAD_FRAMES) == 0, "lead silent");
    int v = audio_ui_sound(UISND_SELECT, AUDIO_VOL_MAX);
    CHECK(v >= 0, "ui sound voice %d", v);
    CHECK(ring_nonzero(ring, 0, 90) == 0, "nothing before the inject margin (%d)", ring_nonzero(ring, 0, 90));
    int early = ring_nonzero(ring, 96, 96 + 1500);
    CHECK(early > 1000, "ui sound already in the lead (%d of 1500 frames)", early);
    // It continues in the regular mix: advance the DMA and pump.
    host_hda_pos = 2000; audio_pump();                    // ring now holds frames 96 .. 4304
    int span = 4304 - 96;
    int total = ring_nonzero(ring, 96, 96 + span);
    static int16_t ref[48000];
    uisnd_render(UISND_SELECT, ref);
    int want = 0;
    int diff = 0;
    for (int i = 0; i < span && i < uisnd_frames(UISND_SELECT); i++) {
        if (ref[i]) want++;
        int got = (int16_t)(ring[2 * (96 + i)] >> 12);
        if (abs(got - ref[i]) > diff) diff = abs(got - ref[i]);
    }
    CHECK(diff <= 1, "injected + continued sound = the rendered sound, seamless at the lead edge (max diff %d)", diff);
    CHECK(total >= want * 9 / 10, "ui sound whole (%d of %d non-zero)", total, want);
    CHECK(audio_ui_sound(UISND_COUNT, 256) < 0, "bad ui sound id");

    // Starved stream: its first write is injected too.
    host_hda_pos = 0;
    audio_init();
    audio_pump();
    int id = audio_stream_open(48000, 1);
    static int16_t sq[4800];
    for (int i = 0; i < 4800; i++) sq[i] = (i / 24) & 1 ? 8000 : -8000;
    CHECK(audio_stream_write(id, sq, 4800) == 4800, "stream write");
    CHECK(ring_nonzero(ring, 96, 96 + 2000) > 1900, "starved stream starts at once (%d)", ring_nonzero(ring, 96, 96 + 2000));
    audio_stream_close(id);
}

// A stream fed in small chunks with jittery timing, the way games and the
// dashboard shell do it (shell_sound keeps 1600 frames queued; the kernel
// mixes 48 ms ahead, so the queue is drained by every pump). What plays must
// be the written samples in order: no gaps (silence) and no overlaps (two
// chunks summed) where one write meets the next.
static int sim_step;                                     // > 0: the "timer refill" pumps every this many frames
static int sim_paced;                                    // open the stream as an app's (jitter buffer)
static int stream_run(int target, int jitter_seed, int stall_every, int *gaps_out)
{
    host_hda_pos = 0;
    audio_init();
    audio_pump();
    const uint32_t *ring = host_hda_ring();
    int id = audio_stream_open(48000, 1);
    if (sim_paced) audio_stream_set_paced(id, 4800, "sim");
    static int16_t chunk[16384];
    unsigned next = 0, seed = (unsigned)jitter_seed, pos = 0;
    int started = 0, expect = 0, bad = 0, gaps = 0, in_gap = 0;
    for (int frame = 0; frame < 400; frame++) {
        // Video frame time 16.7 ms +- up to 6 ms; now and then a 40 ms stall.
        seed = seed * 1103515245u + 12345u;
        int adv = 800 + (int)((seed >> 16) % 577) - 288;
        if (stall_every && frame % stall_every == stall_every - 1) adv = 1920;
        for (int i = 0; i < adv; i++) {                 // the "DMA" plays adv frames
            if (sim_step && i && i % sim_step == 0) { host_hda_pos = pos + (unsigned)i; audio_pump(); }
            int16_t s = (int16_t)(ring[2 * ((pos + i) % HDA_RING_FRAMES)] >> 12);
            if (!started) { if (s) started = 1; else continue; }
            if (s == (int16_t)(1000 + expect % 20000)) { expect++; in_gap = 0; }
            else {
                bad++;
                if (!in_gap) gaps++;
                in_gap = 1;
                for (int k = 1; k < 4000; k++)          // resync on the next written sample
                    if (s == (int16_t)(1000 + (expect + k) % 20000)) { expect += k + 1; in_gap = 0; break; }
            }
        }
        pos += (unsigned)adv;
        host_hda_pos = pos;
        audio_pump();
        // target > 0: top the queue up to target (shell_sound); target < 0:
        // write what the frame took (an emulator making one frame of sound
        // per video frame), after a first write of -target frames.
        int room = target > 0 ? target - audio_stream_queued(id) : frame ? adv : -target;
        for (int i = 0; i < room; i++) chunk[i] = (int16_t)(1000 + (next + i) % 20000);
        if (room > 0) next += (unsigned)audio_stream_write(id, chunk, (uint32_t)room);
    }
    audio_stream_close(id);
    *gaps_out = gaps;
    CHECK(expect > 400 * 700, "stream played (%d samples)", expect);
    return bad;
}

static void test_stream_continuity(void)
{
    int gaps, bad;
    bad = stream_run(1600, 1, 0, &gaps);                 // libpinshell: 2 video frames queued
    CHECK(bad == 0, "shell-style stream continuous: %d bad samples in %d glitches", bad, gaps);
    bad = stream_run(-1600, 7, 0, &gaps);                // emulator: one frame of sound per frame
    CHECK(bad == 0, "emulator-style stream continuous: %d bad samples in %d glitches", bad, gaps);
    bad = stream_run(1600, 3, 25, &gaps);                // + a 40 ms stall each 25 frames
    CHECK(bad == 0, "stream continuous through 40 ms stalls: %d bad samples in %d glitches", bad, gaps);
    // The same with the timer refill: 32 ms lead, a pump every 2 ms.
    audio_lead = AUDIO_LEAD_IRQ_FRAMES;
    audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
    sim_step = 96;
    bad = stream_run(1600, 1, 0, &gaps);
    CHECK(bad == 0, "timer refill, shell-style: %d bad samples in %d glitches", bad, gaps);
    bad = stream_run(-1600, 7, 0, &gaps);
    CHECK(bad == 0, "timer refill, emulator-style: %d bad samples in %d glitches", bad, gaps);
    // (a stream is now buffered by its own queue + 16 ms, not the 32 ms lead:
    // riding out 40 ms stalls takes a 50 ms queue)
    bad = stream_run(2400, 3, 25, &gaps);
    CHECK(bad == 0, "timer refill, 40 ms game stalls: %d bad samples in %d glitches", bad, gaps);
    // an app stream that tops up to less than the jitter threshold still starts
    sim_paced = 1;
    bad = stream_run(1200, 1, 0, &gaps);
    CHECK(bad == 0, "paced, top-up to 25 ms: %d bad samples in %d glitches", bad, gaps);
    sim_paced = 0;
    // Latency: a stream is mixed only audio_stream_ahead in front of the
    // DMA, the rest stays queued (the shell's next UI sound waits behind at
    // most its own queue + 8 ms, not the whole lead).
    host_hda_pos = 0;
    audio_init();
    audio_pump();
    int id = audio_stream_open(48000, 1);
    static int16_t tone[4800];
    for (int i = 0; i < 4800; i++) tone[i] = 5000;
    audio_stream_write(id, tone, 4800);
    const uint32_t *ring = host_hda_ring();
    int ahead = ring_nonzero(ring, AUDIO_STREAM_AHEAD_FRAMES + 1, AUDIO_LEAD_IRQ_FRAMES);
    CHECK(ahead == 0, "stream not mixed past the stream lead (%d frames)", ahead);
    CHECK(ring_nonzero(ring, 96, AUDIO_STREAM_AHEAD_FRAMES) > 250, "stream starts ~2 ms after the DMA");
    int q = audio_stream_queued(id);
    CHECK(q >= 4800 - AUDIO_STREAM_AHEAD_FRAMES && q < 4800, "rest stays queued (%d)", q);
    host_hda_pos = 96; audio_pump();                      // 2 ms later: 96 more frames, contiguous
    CHECK(ring_nonzero(ring, 96, AUDIO_STREAM_AHEAD_FRAMES + 96) >= AUDIO_STREAM_AHEAD_FRAMES - 1,
          "continued seamlessly (%d)", ring_nonzero(ring, 96, AUDIO_STREAM_AHEAD_FRAMES + 96));
    audio_stream_close(id);
    audio_lead = AUDIO_LEAD_FRAMES;
    audio_stream_ahead = 0;
    sim_step = 0;
}

// A naive per-frame pusher (most games and emulators): 800 frames of sound
// per video frame, whatever the frame took. The display runs at 59.94 Hz
// (800.8 frames of 48 kHz per frame), the write lands anywhere in the first
// 6 ms of the frame (game logic jitter), and missed_every > 0 makes every
// n-th frame a missed vsync (two refreshes, one write). The refill pumps
// every period (sim_step). Returns glitches (breaks in the written sequence).
static int naive_run(int paced, int missed_every, int frames, int *bad_out, uint32_t *min_q)
{
    host_hda_pos = 0;
    audio_init();
    audio_pump();
    const uint32_t *ring = host_hda_ring();
    int id = audio_stream_open(48000, 1);
    if (paced) audio_stream_set_paced(id, 4800, "naive");
    static int16_t chunk[2048];
    unsigned next = 0, seed = 12345, pos = 0;
    int started = 0, expect = 0, bad = 0, gaps = 0, in_gap = 0;
    uint32_t acc = 0, mq = 1u << 30;
    for (int frame = 0; frame < frames; frame++) {
        int refresh = missed_every && frame % missed_every == missed_every - 1 ? 2 : 1;
        int adv = 0;
        for (int r = 0; r < refresh; r++) { acc += 8008; adv += (int)(acc / 10); acc %= 10; }   // 800.8 per refresh
        seed = seed * 1103515245u + 12345u;
        int wr_at = (int)((seed >> 16) % 288);                // the write: 0..6 ms into the frame
        for (int i = 0; i < adv; i++) {
            if (i == wr_at) {
                for (int k = 0; k < 800; k++) chunk[k] = (int16_t)(1000 + (next + (unsigned)k) % 20000);
                next += (unsigned)audio_stream_write(id, chunk, 800);
                int q = audio_stream_queued(id);
                if (started && (uint32_t)q < mq) mq = (uint32_t)q;
            }
            if (sim_step && i % sim_step == 0) { host_hda_pos = pos + (unsigned)i; audio_pump(); }
            int16_t s = (int16_t)(ring[2 * ((pos + i) % HDA_RING_FRAMES)] >> 12);
            if (!started) { if (s) { started = 1; expect = s; } continue; }
            // the written ramp, possibly resampled by up to 0.3 %: each output
            // sample is the previous one + 0..2 (or the wrap 20999 -> 1000);
            // silence or a jump is a glitch
            int d = s - expect, ok = s && ((d >= 0 && d <= 2) || expect > 20900 || s < 1100);   // (wrap zone)
            if (ok) { expect = s; in_gap = 0; }
            else {
                bad++;
                if (!in_gap) gaps++;
                in_gap = 1;
                if (s) expect = s;
            }
        }
        pos += (unsigned)adv;
    }
    audio_stream_close(id);
    *bad_out = bad;
    if (min_q) *min_q = mq;
    CHECK(started, "naive stream played");
    return gaps;
}

static void test_naive_pusher(void)
{
    audio_lead = AUDIO_LEAD_IRQ_FRAMES;
    audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
    sim_step = HDA_SEG_FRAMES;                                // the DMA period interrupt: every 4 ms
    int bad, g;
    uint32_t mq;
    g = naive_run(0, 0, 3000, &bad, &mq);
    printf("  naive pusher, 59.94 Hz, unpaced: %d glitches (%d bad samples)\n", g, bad);
    g = naive_run(1, 0, 3000, &bad, &mq);
    printf("  naive pusher, 59.94 Hz, paced:   %d glitches (%d bad samples)\n", g, bad);
    CHECK(g == 0, "paced: a 59.94 Hz per-frame pusher with 6 ms jitter plays clean for 50 s (%d glitches)", g);
    int g0 = naive_run(0, 50, 3000, &bad, &mq);
    g = naive_run(1, 50, 3000, &bad, &mq);
    printf("  + a missed vsync every 50 frames: unpaced %d, paced %d glitches\n", g0, g);
    // a missed frame with one write is 16 ms less sound: more than the 0.3 % speed
    // correction can make up, so some of them must still gap (silence, then a
    // re-primed, bigger cushion): far fewer than without the jitter buffer
    CHECK(g * 20 < g0, "paced: missed vsyncs gap rarely (%d vs %d)", g, g0);
    audio_lead = AUDIO_LEAD_FRAMES;
    audio_stream_ahead = 0;
    sim_step = 0;
}

static void test_hq_quality(void)
{
    host_hda_pos = 0;
    audio_init();
    int id = audio_stream_open(22050, 1);
    static int16_t source[12000], out[24000 * 2];
    for (int i = 0; i < 12000; i++) source[i] = (int16_t)(20000 * sin(2 * M_PI * 1000 * i / 22050));
    CHECK(audio_stream_write(id, source, 12000) == 12000, "HQ source");
    audio_mix(out, 24000);
    double err = 0, signal = 0, worst = 0; int worst_i = 0;
    uint32_t step = (uint32_t)(((uint64_t)22050 << 16) / AUDIO_RATE);
    for (int i = 1000; i < 23000; i++) {
        double target = 20000 * sin(2 * M_PI * 1000 * ((double)i * step / 65536) / 22050);
        double d = out[2 * i] - target;
        err += d * d; signal += target * target;
        if (fabs(d) > worst) { worst = fabs(d); worst_i = i; }
    }
    double db = 10 * log10(signal / err);
    printf("  HQ 22.05 -> 48 kHz analytic sine: %.1f dB (worst %.1f at %d, sample1000 %d)\n", db, worst, worst_i, out[2000]);
    CHECK(db > 61, "HQ analytic reference better than -61 dB (%.1f)", db);
    audio_stream_close(id);
    // A periodic looping sound must filter across its wrap, without treating
    // each loop as a new voice or reading before the loop's start.
    static int16_t loop[4410];
    for (int i = 0; i < 4410; i++) loop[i] = (int16_t)(20000 * sin(2 * M_PI * 1000 * i / 44100));
    id = audio_play(loop, 4410, 44100, 1, 256, 0, 1);
    CHECK(id >= 0, "HQ loop voice");
    audio_mix(out, 24000);
    step = (uint32_t)(((uint64_t)44100 << 16) / AUDIO_RATE);
    err = signal = 0;
    for (int i = 1000; i < 23000; i++) {
        double target = 20000 * sin(2 * M_PI * 1000 * ((double)i * step / 65536) / 44100);
        double d = out[2 * i] - target;
        err += d * d; signal += target * target;
    }
    db = 10 * log10(signal / err);
    printf("  HQ looping 44.1 -> 48 kHz analytic sine: %.1f dB\n", db);
    CHECK(db > 61, "HQ loop wraps meet reference (%.1f)", db);
    audio_stop(id);
}

static void test_capture(void)
{
    host_hda_pos = 0;
    audio_init(); audio_pump();
    CHECK(audio_capture_start(-1, 1) == PIN_E_NOENT, "capture needs a stream");
    int id = audio_stream_open(48000, 2);
    audio_stream_set_paced(id, 4096, "capture-test");
    CHECK(audio_capture_start(id, 0) == PIN_E_INVAL, "zero capture rejected");
    CHECK(audio_capture_start(id, 11) == PIN_E_INVAL, "oversize capture rejected");
    CHECK(audio_capture_start(-1, 1) == 0, "capture auto-selects paced stream");
    static int16_t source[17000 * 2];
    for (int i = 0; i < 17000 * 2; i++) source[i] = (int16_t)(i % 30000);
    int n = audio_stream_write(id, source, 17000);
    CHECK(n == AUDIO_STREAM_FRAMES, "short write is bounded");
    struct audio_capture_info info;
    audio_capture_info(&info);
    CHECK(info.input_bytes == (uint32_t)n * 4, "accepted input captured exactly");
    CHECK(info.offered_frames == 17000 && info.accepted_frames == (uint32_t)n && info.short_writes == 1, "write diagnostics");
    unsigned char data[9000];
    CHECK(audio_capture_read(1, 0, data, sizeof data) == 8192, "capture read lock bounded to 8 KB");
    CHECK(!memcmp(data, source, 8192), "input capture byte exact");
    host_hda_pos = 192;
    audio_pump();
    audio_capture_stop(); audio_capture_info(&info);
    CHECK(!info.active && info.output_bytes == 192 * 4, "played frames captured once");
    CHECK(audio_capture_read(0, info.output_bytes, data, 32) == 0, "output EOF");
    uint32_t before = info.input_bytes;
    audio_stream_write(id, source, 64);
    audio_capture_info(&info);
    CHECK(info.input_bytes == before, "stop freezes recording");
    audio_stream_close(id);
}

int main(void)
{
    audio_init();
    test_iec958();
    test_resample();
    test_pan_volume_clip();
    test_mute_ramp_and_tone();
    test_pump();
    test_uisnd();
    test_low_latency();
    test_stream_continuity();
    test_naive_pusher();
    test_hq_quality();
    test_capture();
    printf(fails ? "audio_test: %d FAILED\n" : "audio_test: all passed\n", fails);
    return fails != 0;
}
