// enc_test.c - host test of encoded audio streams (rc11 stage 5):
// src/kernel/audenc.c (minimp3, dr_flac, stb_vorbis, faad2) and audio.c's
// encoded stream voices with track markers. Fixtures: test/audio/enc
// (make.py: one sine cut at exact samples into tracks, each encoded alone).
// test/audio/build.sh. GPL-2.0-or-later.
//
//  1. Decoders, through a small wrapping ring fed as it empties, tracks
//     joined with markers: MP3 gives back exactly the uncut sine's length
//     (LAME delay / padding cut) and stays close to it across the joins;
//     FLAC is exact (+-1 for the reference's rounding); Vorbis and AAC
//     decode the tone; after a flush (seek) FLAC and MP3 resync.
//  2. Garbage and truncated input: no crash, no hang.
//  3. A stream: 3 MP3 tracks and a 48 kHz one, written on NEED into a 16 KB
//     ring with PIN_MARK_TRACK between them: no gap at the joins, a MARK
//     event per track at the right time, the rate change, one DRAINED.
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "../../src/kernel/audio.h"
#include "../../src/kernel/audenc.h"
#include "../../src/kernel/hdmi_audio.h"

extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct file { uint8_t *d; uint32_t n; };
static struct file load(const char *name)
{
    char path[256];
    snprintf(path, sizeof path, "test/audio/enc/%s", name);
    struct file f = { 0, 0 };
    FILE *fp = fopen(path, "rb");
    if (!fp) { printf("missing %s\n", path); fails++; return f; }
    fseek(fp, 0, SEEK_END);
    f.n = (uint32_t)ftell(fp);
    fseek(fp, 0, SEEK_SET);
    f.d = malloc(f.n + 1);
    if (fread(f.d, 1, f.n, fp) != f.n) f.n = 0;
    fclose(fp);
    return f;
}
static int16_t sine_at(int rate, int i, double f, double amp) { return (int16_t)(int)(amp * 32767 * sin(2 * M_PI * f * i / rate)); }

// ---- 1. decoders through a ring -------------------------------------------------
#define MAXOUT (48000 * 8)
static int16_t dl[MAXOUT];                       // decoded, left channel
static int nd;
static uint32_t drate[8];
static int nrates;

// Feeds the tracks (from byte `from` of the first) through a ring of
// `ring` bytes, a track marker between them, as audio.c does.
static int decode(uint32_t fmt, struct file *t, int nt, uint32_t ring, uint32_t from, int seek)
{
    static uint8_t r[1 << 20];
    struct enc *e = enc_new(fmt);
    if (!e) return -1;
    if (seek) enc_seek(e);
    uint64_t head = 0, tail = 0, marks[8];
    int nm = 0, cur = 0, ended = 0, guard = 0;
    uint32_t off = from;
    nd = 0; nrates = 0;
    for (;;) {
        if (++guard > 2000000) { enc_free(e); return -2; }       // a hang
        // the program writes what fits, marking each track's end
        while (!ended && tail - head < ring) {
            if (off == t[cur].n) {
                if (cur + 1 < nt) { marks[nm++] = tail; cur++; off = 0; continue; }
                ended = 1; break;
            }
            uint32_t k = t[cur].n - off, sp = ring - (uint32_t)(tail - head);
            if (k > sp) k = sp;
            if (k > 1500) k = 1500;                                // small writes, like a network
            for (uint32_t i = 0; i < k; i++) r[(tail + i) % ring] = t[cur].d[off + i];
            tail += k; off += k;
        }
        uint64_t limit = nm ? marks[0] : tail;
        struct enc_src s = { r, ring, head, limit, nm ? 1 : ended };
        const int16_t *out = 0;
        uint32_t rate = 0;
        int n = enc_decode(e, &s, &out, &rate);
        head = s.head;
        if (n > 0) {
            if (!nrates || drate[nrates - 1] != rate) { if (nrates < 8) drate[nrates++] = rate; }
            for (int i = 0; i < n && nd < MAXOUT; i++) dl[nd++] = out[2 * i];
            continue;
        }
        if (n == ENC_DONE) {
            if (nm && head == marks[0]) { for (int k = 1; k < nm; k++) marks[k - 1] = marks[k]; nm--; enc_track(e); continue; }
            if (ended && head == tail) break;
        }
        if (n == ENC_MORE && ended && !nm && head == tail) break;
    }
    enc_free(e);
    return nd;
}

// Signal to error ratio (dB) of dl[a..b) against the sine (level fitted, 0.8..1.1), at the best lag in [-maxlag, maxlag].
static double snr(int a, int b, int rate, double f, double amp, int maxlag, int *lag)
{
    double best = -1e9;
    for (int L = -maxlag; L <= maxlag; L++) {
        double rr = 0, dr = 0, dd = 0;                     // (lossy codecs change the level a little: fit it)
        for (int i = a; i < b; i++) {
            if (i + L < 0) continue;
            double r = sine_at(rate, i + L, f, amp);
            rr += r * r; dr += dl[i] * r; dd += (double)dl[i] * dl[i];
        }
        double g = rr > 0 ? dr / rr : 0, es = g * g * rr, ee = dd - 2 * g * dr + g * g * rr;
        if (g < 0.8 || g > 1.1) continue;
        if (es <= 0) continue;
        double db = ee > 0 ? 10 * log10(es / ee) : 200;
        if (db > best) { best = db; if (lag) *lag = L; }
    }
    return best;
}

static void test_decoders(void)
{
    struct file m[4] = { load("track0.mp3"), load("track1.mp3"), load("track2.mp3"), load("track48.mp3") };
    struct file fl[2] = { load("track0.flac"), load("track1.flac") };
    struct file og = load("tone.ogg"), aac = load("tone.aac");

    // MP3: 3 tracks of one sine -> exactly 77000 samples, close to the sine across the joins
    int n = decode(PIN_AUDIO_ENC_MP3, m, 3, 6000, 0, 0);
    int lag = 0;
    if (getenv("ENC_DEBUG")) { for (int i = 5000; i < 5010; i++) printf("  mp3[%d] %d ref %d\n", i, dl[i], sine_at(44100, i, 441, 0.5)); double d = snr(0, n, 44100, 441, 0.5, 3000, &lag); printf("  (mp3 best lag %d: %.1f dB)\n", lag, d); }
    double all = snr(0, n, 44100, 441, 0.5, 0, &lag);
    double j1 = snr(30000 - 1500, 30000 + 1500, 44100, 441, 0.5, 0, 0), j2 = snr(56000 - 1500, 56000 + 1500, 44100, 441, 0.5, 0, 0);
    printf("  mp3: 3 tracks -> %d samples (77000 cut), %.1f dB; at the joins %.1f / %.1f dB\n", n, all, j1, j2);
    CHECK(n == 77000, "mp3 gapless: %d samples, want 77000", n);
    CHECK(all > 40 && j1 > 35 && j2 > 35, "mp3 close to the uncut sine (%.1f, joins %.1f %.1f dB)", all, j1, j2);
    CHECK(nrates == 1 && drate[0] == 44100, "mp3 rate %u", drate[0]);
    // MP3 with a rate change
    struct file mm[2] = { m[0], m[3] };
    n = decode(PIN_AUDIO_ENC_MP3, mm, 2, 6000, 0, 0);
    CHECK(n == 30000 + 24000 && nrates == 2 && drate[0] == 44100 && drate[1] == 48000, "mp3 44.1 -> 48 kHz: %d samples, rates %u %u", n, drate[0], drate[1]);

    // FLAC: exact (the reference rounds the same sine; +-1)
    n = decode(PIN_AUDIO_ENC_FLAC, fl, 2, 48 * 1024, 0, 0);
    int maxd = 0;
    for (int i = 0; i < n && i < 37000; i++) { int d = abs(dl[i] - sine_at(44100, i, 300, 0.4)); if (d > maxd) maxd = d; }
    if (getenv("ENC_DEBUG")) for (int i = 0; i < 8; i++) printf("  flac[%d] %d ref %d / at 4096: %d ref %d\n", i, dl[i], sine_at(44100, i, 300, 0.4), dl[4096 + i], sine_at(44100, 4096 + i, 300, 0.4));
    printf("  flac: 2 tracks -> %d samples (37000), largest difference %d\n", n, maxd);
    CHECK(n == 37000 && maxd <= 1, "flac exact and gapless (%d samples, diff %d)", n, maxd);
    // FLAC seek: from the middle of track 0 (no header): finds a frame, then exact from there
    n = decode(PIN_AUDIO_ENC_FLAC, fl, 1, 48 * 1024, 0, 0);          // (first: learn STREAMINFO)
    {
        struct enc *e = enc_new(PIN_AUDIO_ENC_FLAC);
        static uint8_t r[65536];
        // the header, then a flush, then bytes from the middle
        uint32_t hdr = 0;
        for (uint32_t i = 4; i + 4 < fl[0].n; ) { uint32_t len = (uint32_t)fl[0].d[i + 1] << 16 | fl[0].d[i + 2] << 8 | fl[0].d[i + 3]; int last = fl[0].d[i] & 0x80; i += 4 + len; if (last) { hdr = i; break; } }
        memcpy(r, fl[0].d, hdr);
        struct enc_src s = { r, sizeof r, 0, hdr, 0 };
        const int16_t *out; uint32_t rate;
        for (int k = 0; k < 20 && s.head < hdr; k++) enc_decode(e, &s, &out, &rate);
        enc_seek(e);
        uint32_t mid = hdr + (fl[0].n - hdr) / 2, len = fl[0].n - mid;       // inside the frames (not the padding)
        memcpy(r, fl[0].d + mid, len);
        struct enc_src s2 = { r, sizeof r, 0, len, 1 };
        nd = 0;
        for (int k = 0; k < 200; k++) {
            int got = enc_decode(e, &s2, &out, &rate);
            if (got > 0) for (int i = 0; i < got; i++) dl[nd++] = out[2 * i];
            if (got == ENC_DONE) break;
        }
        int at = 20000 - nd, ok = nd > 100;                  // it ends where the track ends: exact from its start
        for (int i = 0; i < nd && ok; i++) if (abs(dl[i] - sine_at(44100, at + i, 300, 0.4)) > 1) ok = 0;
        if (!ok) at = -1;
        printf("  flac seek: resynced %d samples into the track, %d decoded\n", at, nd);
        CHECK(at > 0 && at % 4096 == 0, "flac seek resyncs on a frame, exact from there (at %d, %d samples)", at, nd);
        enc_free(e);
    }
    // MP3 seek: from the middle of the 3 tracks
    n = decode(PIN_AUDIO_ENC_MP3, m + 1, 1, 6000, m[1].n / 2, 1);
    {
        int L = 0;
        double d = snr(1200, n - 3000, 44100, 441, 0.5, 60, &L);   // (the end: the encoder's padding, no longer cut after a seek)
        printf("  mp3 seek: %d samples from mid-track, %.1f dB against the sine\n", n, d);
        CHECK(n > 8000 && d > 30, "mp3 seek resyncs (%d samples, %.1f dB)", n, d);
    }

    // Vorbis and AAC: the 1 s 600 Hz tone at 48 kHz
    n = decode(PIN_AUDIO_ENC_VORBIS, &og, 1, 16384, 0, 0);
    double dv = snr(2000, n > 46000 ? 46000 : n, 48000, 600, 0.5, 0, &lag);
    printf("  vorbis: %d samples (48000), %.1f dB\n", n, dv);
    CHECK(n >= 47000 && n <= 50000 && dv > 30 && drate[0] == 48000, "vorbis decodes the tone (%d, %.1f dB, %u Hz)", n, dv, drate[0]);
#if USE_AAC
    n = decode(PIN_AUDIO_ENC_AAC, &aac, 1, 16384, 0, 0);
    double da = snr(4000, n > 44000 ? 44000 : n, 48000, 600, 0.5, 3000, &lag);
    printf("  aac (adts): %d samples, %.1f dB (lag %d)\n", n, da, lag);
    CHECK(n >= 45000 && da > 30 && drate[0] == 48000, "aac decodes the tone (%d, %.1f dB, %u Hz)", n, da, drate[0]);
#else
    (void)aac;
#endif

    // decode cost on this host (the Pi's A72: a few times more)
    {
        uint32_t f[4] = { PIN_AUDIO_ENC_MP3, PIN_AUDIO_ENC_FLAC, PIN_AUDIO_ENC_VORBIS, PIN_AUDIO_ENC_AAC };
        struct file *src[4] = { m, fl, &og, &aac };
        int nt[4] = { 3, 2, 1, 1 };
        const char *nm[4] = { "mp3", "flac", "vorbis", "aac" };
        printf("  cost per second of audio on this host:");
        for (int k = 0; k < 4; k++) {
            if (!enc_supported(f[k])) continue;
            clock_t t0 = clock();
            long frames = 0;
            for (int r = 0; r < 10; r++) frames += decode(f[k], src[k], nt[k], 64 * 1024, 0, 0);
            double sec = (double)(clock() - t0) / CLOCKS_PER_SEC;
            printf(" %s %.2f ms", nm[k], frames ? sec * 1000 / (frames / (double)drate[0]) : 0);
        }
        printf("\n");
    }

    // 2. garbage and cut input: every decoder survives and ends
    unsigned seed = 1;
    uint32_t fmts[4] = { PIN_AUDIO_ENC_MP3, PIN_AUDIO_ENC_FLAC, PIN_AUDIO_ENC_VORBIS, PIN_AUDIO_ENC_AAC };
    struct file src[4] = { m[0], fl[0], og, aac };
    int bad = 0;
    for (int it = 0; it < 400; it++) {
        int c = it % 4;
        if (!enc_supported(fmts[c])) continue;
        static uint8_t g[40000];
        uint32_t len = src[c].n < sizeof g ? src[c].n : sizeof g;
        memcpy(g, src[c].d, len);
        int mode = (it / 4) % 3;
        for (uint32_t i = 0; i < len; i++) {
            seed = seed * 1103515245u + 12345u;
            if (mode == 0 && (seed >> 16) % 50 == 0) g[i] = (uint8_t)(seed >> 8);   // flipped bytes
            if (mode == 2) g[i] = (uint8_t)(seed >> 8);                              // all noise
        }
        if (mode == 1) len = len * ((seed >> 16) % 100) / 100;                       // cut short
        struct file f = { g, len };
        int r = decode(fmts[c], &f, 1, 48 * 1024, 0, 0);
        if (r == -2) bad++;
    }
    printf("  garbage: 400 damaged / cut / noise inputs, %d hangs\n", bad);
    CHECK(bad == 0, "decoders end on damaged input (%d hangs)", bad);
}

// ---- 3. an encoded stream with track markers ---------------------------------------
static int game;
static unsigned pos;
static int16_t outl[48000 * 8];
static int nout;
static void start(void)
{
    host_hda_pos = 0; pos = 0; nout = 0;
    audio_init();
    audio_lead = AUDIO_LEAD_IRQ_FRAMES;
    audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
    audio_pump();
}
static void play(int n)
{
    const uint32_t *ring = host_hda_ring();
    for (int i = 0; i < n; i++) {
        if ((pos + (unsigned)i) % HDA_SEG_FRAMES == 0) { host_hda_pos = (pos + (unsigned)i) % HDA_RING_FRAMES; audio_pump(); }
        unsigned j = (pos + (unsigned)i) % HDA_RING_FRAMES;
        if (nout < (int)(sizeof outl / 2)) outl[nout++] = (int16_t)(ring[2 * j] >> 12);
    }
    pos += (unsigned)n;
    host_hda_pos = pos % HDA_RING_FRAMES;
    audio_pump();
}

static void test_stream(void)
{
    struct file t[4] = { load("track0.mp3"), load("track1.mp3"), load("track2.mp3"), load("track48.mp3") };
    static uint8_t ring[16384] __attribute__((aligned(16)));
    start();
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt.format = PIN_AUDIO_ENC_MP3;
    c.ring = (uint64_t)(uintptr_t)ring;
    c.ring_bytes = sizeof ring;
    c.low_water_ms = 1500;                                  // 16 KB of 96 kbps is ~1.3 s, + ~1 s decoded: NEED often
    int h = ax_stream_create(&game, &c);
    CHECK(h >= 0, "create %d", h);
    int cur = 0, ended = 0, needs = 0, drains = 0, early = -1;
    uint32_t off = 0;
    int mark_at[4], nmark = 0, mark_id[4];
    for (int frame = 0; frame < 48000 * 7 / 800 && !drains; frame++) {
        struct ax_event e[16];
        int n = ax_take_events(&game, e, 16);
        int write = frame == 0;
        for (int i = 0; i < n; i++) {
            if (e[i].type == AX_EV_NEED) { needs++; write = 1; if (e[i].value <= 0 || e[i].value > 16384) needs = -1000; if (getenv("ENC_DEBUG")) printf("  NEED at %d free %d, track %d off %u\n", nout, e[i].value, cur, off); }
            if (e[i].type == AX_EV_MARK && nmark < 4) { mark_id[nmark] = e[i].value; mark_at[nmark++] = nout; }
            if (e[i].type == AX_EV_DRAINED) { drains++; early = e[i].value; }
        }
        while (write && !ended) {                           // the program: what fits, a marker per track
            if (off == t[cur].n) {
                if (cur + 1 < 4) { ax_stream_mark(&game, h, PIN_MARK_TRACK, (uint32_t)(cur + 1)); cur++; off = 0; continue; }
                ax_stream_end(&game, h); ended = 1; break;
            }
            int64_t r = ax_stream_write(&game, h, t[cur].d + off, t[cur].n - off);
            if (r <= 0) break;
            off += (uint32_t)r;
        }
        play(800);                                          // 60 frames a second
    }
    // where the joins should be on the output: track starts at 44.1 kHz -> 48 kHz
    int first = 0;
    while (first < nout && !outl[first]) first++;
    int want[3] = { first + (int)(30000 * 48000LL / 44100), first + (int)(56000 * 48000LL / 44100), first + (int)(77000 * 48000LL / 44100) };
    int gap = 0, run = 0;
    int last = nout - 1;
    while (last > 0 && !outl[last]) last--;
    for (int i = first; i <= last; i++) { if (!outl[i]) { run++; if (run > gap) gap = run; } else run = 0; }
    printf("  stream: %d NEED, marks", needs);
    for (int k = 0; k < nmark; k++) printf(" %d@%+d", mark_id[k], mark_at[k] - want[k < 3 ? k : 2]);
    printf(" (frames from the join), longest silence inside %d frames, played %.2f s (want %.2f), DRAINED %d (%d)\n",
           gap, (last - first + 1) / 48000.0, 77000 / 44100.0 + 0.5, drains, early);
    CHECK(needs >= 1, "NEED, its value the free compressed bytes (%d)", needs);
    CHECK(nmark == 3 && mark_id[0] == 1 && mark_id[1] == 2 && mark_id[2] == 3, "3 MARK events in order (%d)", nmark);
    for (int k = 0; k < nmark && k < 3; k++)
        CHECK(abs(mark_at[k] - want[k]) < 1600, "mark %d within 1600 frames of its join (%+d)", k + 1, mark_at[k] - want[k]);
    CHECK(gap < 4, "no gap at the joins (a silence of %d frames)", gap);
    CHECK(fabs((last - first + 1) / 48000.0 - (77000 / 44100.0 + 0.5)) < 0.03, "plays the 4 tracks' length (%.3f s)", (last - first + 1) / 48000.0);
    CHECK(drains == 1 && early == 0, "one DRAINED at the end (%d, %d)", drains, early);
    // the 48 kHz track plays at its own rate: 480 Hz has a 100-frame period
    int zc = 0;
    for (int i = want[2] + 2000; i < want[2] + 12000 && i < nout; i++) if ((outl[i - 1] < 0) != (outl[i] < 0)) zc++;
    CHECK(zc >= 196 && zc <= 204, "48 kHz track at 48 kHz (%d zero crossings in 10000 frames, want 200)", zc);
    struct pin_voice_state st;
    CHECK(ax_voice_state(&game, h, &st) == 0 && st.state == PIN_VSTATE_DRAINED, "state DRAINED");
    ax_voice_destroy(&game, h);
    // limits: 4 encoded streams at once, then PIN_E_NOMEM; unknown codec
    int hs[5];
    for (int k = 0; k < 5; k++) { static uint8_t r5[5][16384] __attribute__((aligned(16))); c.ring = (uint64_t)(uintptr_t)r5[k]; hs[k] = ax_stream_create(&game, &c); }
    CHECK(hs[3] >= 0 && hs[4] == PIN_E_NOMEM, "4 encoded streams, the 5th refused (%d %d)", hs[3], hs[4]);
    c.fmt.format = 255;
    CHECK(ax_stream_create(&game, &c) == PIN_E_INVAL, "unknown encoded format rejected");
    ax_owner_gone(&game);
}

static void test_opus(void)
{
    struct file tone = load("tone.opus"), big = load("long-frame.opus");
    CHECK(enc_supported(PIN_AUDIO_ENC_OPUS), "Opus format supported");
    int n = decode(PIN_AUDIO_ENC_OPUS, &tone, 1, 257, 0, 0), lag = 0;
    double db = snr(2400, 46000, 48000, 997, .125, 0, &lag);
    printf("  opus: %d samples, %.1f dB, 257-byte wrapping input ring\n", n, db);
    CHECK(n == 48000 && nrates == 1 && drate[0] == 48000, "Opus exact pre-skip/end-trim length (%d)", n);
    CHECK(db > 35, "Opus tone at expected phase and level (%.1f dB)", db);
    struct file pair[2] = { tone, tone };
    n = decode(PIN_AUDIO_ENC_OPUS, pair, 2, 1024, 0, 0);
    CHECK(n == 96000, "Opus marker resets decoder/pre-skip and joins exact lengths (%d)", n);
    n = decode(PIN_AUDIO_ENC_OPUS, &big, 1, 1024, 0, 0);
    db = snr(1200, 14000, 48000, 997, .15, 0, &lag);
    CHECK(n == 15024 && db > 30, "120ms Opus packet and fractional final duration (%d, %.1f dB)", n, db);
    // Every cut in the headers and sampled cuts through packets; bad CRCs/noise.
    uint8_t *damaged = malloc(tone.n);
    for (int k = 0; k < 180; k++) {
        uint32_t size = k < 80 ? (uint32_t)k : (uint32_t)(k - 80) * tone.n / 100;
        struct file cut = { tone.d, size };
        CHECK(decode(PIN_AUDIO_ENC_OPUS, &cut, 1, 1024, 0, 0) >= 0, "cut Opus does not hang (%u)", size);
        if (damaged) {
            memcpy(damaged, tone.d, tone.n); damaged[(unsigned)k * 89 % tone.n] ^= 0xff;
            struct file bad = { damaged, tone.n };
            CHECK(decode(PIN_AUDIO_ENC_OPUS, &bad, 1, 1024, 0, 0) >= 0, "damaged Opus does not hang");
        }
    }
    free(damaged);
    start();
    static uint8_t ring[16384] __attribute__((aligned(16)));
    struct pin_stream_cfg cfg = {0}; cfg.size = sizeof cfg;
    cfg.fmt.format = PIN_AUDIO_ENC_OPUS; cfg.ring = (uint64_t)(uintptr_t)ring;
    cfg.ring_bytes = sizeof ring; cfg.low_water_ms = 100;
    int h = ax_stream_create(&game, &cfg);
    CHECK(h >= 0 && ax_stream_write(&game, h, tone.d, tone.n) == (int64_t)tone.n && ax_stream_end(&game, h) == 0, "Opus handle stream accepts encoded track");
    play(96000);
    struct pin_voice_state state;
    CHECK(ax_voice_state(&game, h, &state) == 0 && state.state == PIN_VSTATE_DRAINED && state.frames_played >= 47900 && state.frames_played <= 48000,
          "Opus stream plays and drains (%llu frames, state%u)", (unsigned long long)state.frames_played, state.state);
    ax_owner_gone(&game);
    free(tone.d); free(big.d);
}


// A decoder clone must continue bit for bit while its original allocations
// remain live: malloc cannot accidentally return the original addresses.
static uint8_t saved_decoder[4*1024*1024];
static uint64_t saved_used,saved_at,saved_limit;
static int state_put(const void *p,uint64_t n){if(n>sizeof saved_decoder-saved_used)return -1;memcpy(saved_decoder+saved_used,p,(size_t)n);saved_used+=n;return 0;}
static int state_get(void *p,uint64_t n){if(n>saved_limit-saved_at)return -1;memcpy(p,saved_decoder+saved_at,(size_t)n);saved_at+=n;return 0;}
static int drain_clone(struct enc *e,struct enc_src *s,int16_t *pcm){
 int frames=0;
 for(int guard=0;guard<10000;guard++){
  const int16_t *p=0;uint32_t rate=0;int n=enc_decode(e,s,&p,&rate);
  if(n>0){if(frames+n>MAXOUT)return -1;memcpy(pcm+frames*2,p,(size_t)n*4);frames+=n;}
  else if(n==ENC_DONE||n==ENC_MORE)return frames;
 }
 return -1;
}
static void test_decoder_suspend(void){
 const char *names[]={"track0.mp3","track0.flac","tone.ogg","tone.aac","tone-he.aac","tone-hev2.aac","tone.opus","long-frame.opus"};
 const uint32_t formats[]={PIN_AUDIO_ENC_MP3,PIN_AUDIO_ENC_FLAC,PIN_AUDIO_ENC_VORBIS,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_OPUS,PIN_AUDIO_ENC_OPUS};
 int16_t *ref=malloc(MAXOUT*4),*got=malloc(MAXOUT*4);
 for(unsigned k=0;k<sizeof formats/sizeof *formats;k++){
  struct file f=load(names[k]);
  for(int step=0;step<4;step++){
   struct enc *e=enc_new(formats[k]);struct enc_src s={f.d,f.n,0,f.n,1};
   for(int j=0;j<step*3;j++){const int16_t *p;uint32_t rate;enc_decode(e,&s,&p,&rate);}
   saved_used=0;int ok=enc_snapshot(e,state_put);CHECK(ok==0,"snapshot %s step%d",names[k],step);if(ok){enc_free(e);continue;}
   struct enc_src copy=s;saved_at=0;saved_limit=saved_used;struct enc *clone=enc_restore(state_get);
   CHECK(clone!=0,"restore %s step%d (%llu bytes)",names[k],step,(unsigned long long)saved_used);
   if(clone){int n=drain_clone(e,&s,ref);enc_free(e);e=0;int m=drain_clone(clone,&copy,got);
    CHECK(n>=0&&m==n&&!memcmp(ref,got,(size_t)n*4),"exact continuation %s step%d (%d/%d frames)",names[k],step,n,m);enc_free(clone);}
   enc_free(e);
   uint8_t old=saved_decoder[0];saved_decoder[0]^=1;saved_at=0;saved_limit=saved_used;clone=enc_restore(state_get);CHECK(!clone,"bad decoder header rejected");enc_free(clone);saved_decoder[0]=old;
   old=saved_decoder[24];saved_decoder[24]^=1;saved_at=0;clone=enc_restore(state_get);CHECK(!clone,"different kernel decoder state rejected");enc_free(clone);saved_decoder[24]=old;
   saved_at=0;saved_limit=saved_used-1;clone=enc_restore(state_get);CHECK(!clone,"truncated %s state rejected",names[k]);enc_free(clone);
  }
  free(f.d);
 }
 free(ref);free(got);
}

static void test_encoded_voice_suspend(void){
 const char *names[]={"track0.mp3","track0.flac","tone.ogg","tone.aac","tone-he.aac","tone-hev2.aac","tone.opus"};
 const uint32_t formats[]={PIN_AUDIO_ENC_MP3,PIN_AUDIO_ENC_FLAC,PIN_AUDIO_ENC_VORBIS,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_AAC,PIN_AUDIO_ENC_OPUS};
 static uint8_t ring[262144] __attribute__((aligned(16)));static int16_t ref[8192],got[8192];
 for(unsigned k=0;k<sizeof formats/sizeof *formats;k++){
  struct file f=load(names[k]);start();struct pin_stream_cfg c={0};c.size=sizeof c;c.fmt.format=formats[k];c.ring=(uint64_t)(uintptr_t)ring;c.ring_bytes=sizeof ring;
  int h=ax_stream_create(&game,&c);CHECK(h>=0,"suspend stream create %s",names[k]);
  CHECK(ax_stream_write(&game,h,f.d,f.n)==f.n&&ax_stream_mark(&game,h,PIN_MARK_TRACK,77)==0&&ax_stream_write(&game,h,f.d,f.n)==f.n&&ax_stream_end(&game,h)==0,"queue two encoded tracks %s",names[k]);
  play(4800);ax_owner_hold(&game,1);struct pin_voice_state a,b;ax_voice_state(&game,h,&a);
  saved_used=saved_at=0;int ok=ax_snapshot(&game,state_put);CHECK(ok==0,"voice snapshot %s",names[k]);
  ax_owner_hold(&game,0);audio_mix(ref,4096);ax_owner_hold(&game,1);ax_owner_gone(&game);
  if(!ok){saved_at=0;saved_limit=saved_used;CHECK(ax_restore(&game,state_get)==0,"voice restore %s",names[k]);
   CHECK(ax_voice_state(&game,h,&b)==0&&b.frames_played==a.frames_played&&b.queued_bytes==a.queued_bytes,"same handle and buffered timeline %s",names[k]);
   ax_owner_hold(&game,0);audio_mix(got,4096);CHECK(!memcmp(ref,got,sizeof ref),"restored PCM/resampler/ramp exact %s",names[k]);
   play(3*48000);CHECK(ax_voice_state(&game,h,&b)==0&&b.state==PIN_VSTATE_DRAINED&&b.last_mark==77,"restored decoder crosses marker and drains %s state%u mark%u",names[k],b.state,b.last_mark);
  }
  ax_owner_gone(&game);free(f.d);
 }
}

int main(void)
{
    test_decoder_suspend();
    test_encoded_voice_suspend();
    test_decoders();
    test_stream();
    test_opus();
    printf(fails ? "enc_test: %d FAILED\n" : "enc_test: all passed\n", fails);
    return fails != 0;
}
