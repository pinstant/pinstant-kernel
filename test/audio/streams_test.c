// Host test of the programs' audio (src/kernel/audio.c ax_*: sounds,
// voices, streams; docs/audio-streams.md): a synthetic game with sound
// effects played as sounds and music streamed on PIN_EV_AUDIO_NEED, with
// jittery pause points and stalls, against the DMA period refill (a pump
// every 4 ms, 32 ms lead, streams mixed 16 ms ahead). test/audio/build.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include "../../src/kernel/audio.h"
#include "../../src/kernel/soundfile.h"
#include "../../src/kernel/audio_echo.h"
#include "../../src/kernel/hdmi_audio.h"

extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int game, game2, game3;                    // owners (the programs)
static unsigned pos;                              // DMA position (frames, absolute)
static int16_t outl[48000 * 12], outr[48000 * 12];
static int nout;

static void start(void)
{
    host_hda_pos = 0;
    pos = 0;
    nout = 0;
    audio_init();
    audio_lead = AUDIO_LEAD_IRQ_FRAMES;
    audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
    audio_pump();
}

// The DMA plays n frames (a pump at every period, as the interrupt does);
// what it played is appended to outl / outr.
static void play(int n)
{
    const uint32_t *ring = host_hda_ring();
    for (int i = 0; i < n; i++) {
        if ((pos + (unsigned)i) % HDA_SEG_FRAMES == 0) { host_hda_pos = (pos + (unsigned)i) % HDA_RING_FRAMES; audio_pump(); }
        unsigned j = (pos + (unsigned)i) % HDA_RING_FRAMES;
        if (nout < (int)(sizeof outl / 2)) { outl[nout] = (int16_t)(ring[2 * j] >> 12); outr[nout] = (int16_t)(ring[2 * j + 1] >> 12); nout++; }
    }
    pos += (unsigned)n;
    host_hda_pos = pos % HDA_RING_FRAMES;
    audio_pump();
}

static struct pin_audio_fmt fmt(uint32_t rate, int ch, int f)
{
    struct pin_audio_fmt x = { rate, (uint16_t)ch, (uint16_t)f, { 0, 0 } };
    return x;
}

// ---- music on NEED, effects on top -----------------------------------------
static int16_t music_ring[48000 * 2];             // 2 s, mono s16
static unsigned music_next;
static int needs, drains;

static void feed(int h)
{
    static int16_t chunk[4800];
    for (;;) {
        for (int k = 0; k < 4800; k++) chunk[k] = (int16_t)(1000 + (music_next + (unsigned)k) % 20000);
        int64_t r = ax_stream_write(&game, h, chunk, sizeof chunk);
        if (r < 0) { CHECK(0, "write %lld", (long long)r); return; }
        music_next += (unsigned)(r / 2);
        if (r < (int64_t)sizeof chunk) return;
    }
}

static void events(int music)
{
    struct ax_event e[16];
    int n = ax_take_events(&game, e, 16);
    for (int i = 0; i < n; i++) {
        if (e[i].type == AX_EV_NEED && e[i].voice == music) { needs++; feed(music); }
        if (e[i].type == AX_EV_DRAINED && e[i].voice == music) drains++;
    }
}

static void test_music_on_need(void)
{
    start();
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt = fmt(48000, 1, AX_S16);
    c.ring = (uint64_t)(uintptr_t)music_ring;
    c.ring_bytes = sizeof music_ring;
    c.low_water_ms = 250;
    int h = ax_stream_create(&game, &c);
    CHECK(h >= 0, "stream create %d", h);
    // the game: pause points every 16.7 ms +- 6 ms, a 40 ms stall every 25 frames
    unsigned seed = 99;
    int frames = 600;                                         // ~10 s
    for (int f = 0; f < frames; f++) {
        seed = seed * 1103515245u + 12345u;
        int adv = 800 + (int)((seed >> 16) % 577) - 288;
        if (f % 25 == 24) adv = 1920;
        play(adv);
        events(h);
    }
    // the ramp, exactly (48 kHz: no resampling): no gap, no repeat
    int startat = -1, bad = 0, expect = 0;
    for (int i = 0; i < nout; i++) {
        int s = outl[i];
        if (startat < 0) { if (s) { startat = i; expect = s; } continue; }
        int want = expect + 1 > 20999 ? 1000 : expect + 1;
        if (s != want) bad++;
        expect = s;
    }
    printf("  music on NEED: %d NEED events, starts at %.1f ms, %d bad samples in %.1f s\n",
           needs, startat / 48.0, bad, nout / 48000.0);
    CHECK(startat >= 0 && startat < 48 * 300, "music starts once the first NEED was answered (%d)", startat);
    CHECK(bad == 0, "music continuous through jitter and 40 ms stalls (%d bad)", bad);
    CHECK(needs >= 5, "fed on NEED events (%d: a 2 s ring refilled at 250 ms)", needs);
    CHECK(drains == 0, "no run-out (%d)", drains);
    struct pin_voice_state st;
    CHECK(ax_voice_state(&game, h, &st) == 0 && st.state == PIN_VSTATE_PLAYING && st.underruns == 0, "playing, no underruns");
    // the end: no more data, audio_stream_end -> one DRAINED(0), the last 2 ms fade
    ax_stream_end(&game, h);
    int n0 = nout;
    for (int f = 0; f < 200 && !drains; f++) { play(800); events(h); }
    play(4800);
    events(h);
    CHECK(drains == 1, "one DRAINED after the end (%d)", drains);
    CHECK(ax_voice_state(&game, h, &st) == 0 && st.state == PIN_VSTATE_DRAINED && st.underruns == 0, "drained, not an underrun (%u, %u)", st.state, st.underruns);
    int last = -1;
    for (int i = n0; i < nout; i++) if (outl[i]) last = i;
    int jump = 0;
    for (int i = n0 + 1; i < nout; i++) { int d = abs(outl[i] - outl[i - 1]); if (d > jump && !(outl[i - 1] > 20900 && outl[i] < 1100)) jump = d; }
    CHECK(last > n0 && abs(outl[last]) < 400, "the tail fades to ~0 (last %d)", last >= 0 ? outl[last] : 0);
    CHECK(jump < 400, "no click at the end (max step %d)", jump);
    // played again: more data, PLAY
    music_next = 0;
    feed(h);
    CHECK(ax_voice_ctl(&game, h, PIN_VOICE_OP_PLAY, 0, 0) == 0, "play again");
    play(4800);
    CHECK(ax_voice_state(&game, h, &st) == 0 && st.state == PIN_VSTATE_PLAYING, "playing again (%u)", st.state);
    ax_voice_destroy(&game, h);
    CHECK(ax_voice_state(&game, h, &st) < 0, "destroyed: stale handle");
}

// ---- run-out: stop cleanly, or (RESUME) re-prime ------------------------------
static void test_run_out(void)
{
    start();
    static int16_t ring[9600];
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt = fmt(48000, 1, AX_S16);
    c.ring = (uint64_t)(uintptr_t)ring;
    c.ring_bytes = sizeof ring;
    c.low_water_ms = 40;
    int h = ax_stream_create(&game, &c);
    static int16_t sq[4800];
    for (int i = 0; i < 4800; i++) sq[i] = 12000;
    CHECK(ax_stream_write(&game, h, sq, sizeof sq) == (int64_t)sizeof sq, "write 100 ms");
    int n0 = nout;
    play(48 * 300);                                          // nobody feeds it
    struct ax_event e[8];
    int n = ax_take_events(&game, e, 8), dr = -1, nd = 0;
    for (int i = 0; i < n; i++) { if (e[i].type == AX_EV_DRAINED) { dr = e[i].value; nd++; } }
    CHECK(nd == 1 && dr == 1, "ran dry: one DRAINED(1) (%d, %d)", nd, dr);
    struct pin_voice_state st;
    ax_voice_state(&game, h, &st);
    CHECK(st.state == PIN_VSTATE_DRAINED && st.underruns == 1, "drained, one underrun (%u %u)", st.state, st.underruns);
    int nz = 0, last = 0, jump = 0, on = 0;
    for (int i = n0; i < nout; i++) {
        if (outl[i]) { nz++; last = i; }
        if (on) { int d = abs(outl[i] - outl[i - 1]); if (d > jump) jump = d; }
        if (outl[i]) on = 1;                                 // (from the first sample: the start is a step)
    }
    CHECK(nz >= 4700 && nz <= 4800, "all of it played, then silence (%d)", nz);
    CHECK(jump <= 12000 / 96 + 200, "faded out, no click (max step %d)", jump);
    (void)last;
    ax_voice_destroy(&game, h);

    // RESUME (emulators, the old API): waits silently and re-primes
    c.flags = PIN_STREAM_RESUME;
    c.start_ms = 30;
    h = ax_stream_create(&game, &c);
    ax_stream_write(&game, h, sq, sizeof sq);
    play(48 * 300);
    n = ax_take_events(&game, e, 8);
    nd = 0;
    for (int i = 0; i < n; i++) if (e[i].type == AX_EV_DRAINED) nd++;
    CHECK(nd == 0, "RESUME: no DRAINED (%d)", nd);
    n0 = nout;
    ax_stream_write(&game, h, sq, 48 * 20 * 2);              // 20 ms: below the 30 ms start level
    play(48 * 50);
    nz = 0;
    for (int i = n0; i < nout; i++) if (outl[i]) nz++;
    CHECK(nz == 0, "RESUME: waits for its start level (%d)", nz);
    ax_stream_write(&game, h, sq, 48 * 20 * 2);
    play(48 * 100);
    nz = 0;
    for (int i = n0; i < nout; i++) if (outl[i]) nz++;
    CHECK(nz >= 48 * 39, "RESUME: re-primed and played (%d)", nz);
    ax_owner_gone(&game);
    CHECK(ax_voice_state(&game, h, &st) < 0, "owner gone: stale");
}

// ---- sound effects -------------------------------------------------------------
static int16_t blip[9600], hum[24000], flat[24000];

static void test_sounds(void)
{
    start();
    for (int i = 0; i < 9600; i++) blip[i] = (int16_t)(1 + i);          // 0.2 s ramp
    for (int i = 0; i < 24000; i++) hum[i] = (int16_t)(-12000 + i);     // 0.5 s ramp (a seam would show)
    for (int i = 0; i < 24000; i++) flat[i] = 16000;
    struct pin_audio_fmt m48 = fmt(48000, 1, AX_S16);
    int sb = ax_sound_load(&game, blip, sizeof blip, &m48);
    int shum = ax_sound_load(&game, hum, sizeof hum, &m48);
    int sflat = ax_sound_load(&game, flat, sizeof flat, &m48);
    CHECK(sb >= 0 && shum >= 0 && sflat >= 0, "sounds loaded");
    play(2000);
    // a blip: starts within a period of the call, sample-exact
    int at = nout;
    unsigned dma = pos;
    int v1 = ax_play(&game, sb, NULL);
    CHECK(v1 >= 0, "play");
    play(12000);
    int first = -1;
    for (int i = at; i < nout; i++) if (outl[i]) { first = i; break; }
    CHECK(first >= 0 && first - at <= 96 + 1, "starts ~2 ms after the call (%d frames)", first - at);
    int exact = 1;
    for (int i = 0; i < 9600 && first >= 0; i++) if (outl[first + i] != blip[i] || outr[first + i] != blip[i]) { exact = 0; break; }
    CHECK(exact, "the blip is sample-exact");
    struct pin_voice_state st;
    CHECK(ax_voice_state(&game, v1, &st) == 0 && st.state == PIN_VSTATE_STOPPED, "ended by itself: STOPPED (%u)", st.state);
    CHECK(ax_voice_ctl(&game, v1, PIN_VOICE_OP_PLAY, 0, 0) == 0, "an ended voice plays again");
    play(12000);
    (void)dma;

    // the looped hum: no seam over 2 s
    struct pin_voice_cfg lc = { 0 };
    lc.size = sizeof lc;
    lc.flags = PIN_VOICE_LOOP;
    at = nout;
    int vh = ax_play(&game, shum, &lc);
    play(96000);
    int s0 = -1, bad = 0;
    for (int i = at; i < nout; i++) {
        if (s0 < 0) { if (outl[i]) s0 = i; continue; }
        int prev = outl[i - 1], want = prev + 1 > 11999 ? -12000 : prev + 1;
        if (outl[i] != want) bad++;
    }
    CHECK(s0 >= 0 && bad == 0, "loop: seamless (%d bad)", bad);
    // pause / resume: same place, no clicks
    ax_voice_state(&game, vh, &st);
    uint64_t f0 = st.frames_played;
    ax_voice_ctl(&game, vh, PIN_VOICE_OP_PAUSE, 0, 0);
    play(4800);
    ax_voice_state(&game, vh, &st);
    uint64_t f1 = st.frames_played;
    play(9600);
    ax_voice_state(&game, vh, &st);
    CHECK(st.state == PIN_VSTATE_PAUSED && st.frames_played == f1 && f1 > f0, "paused holds its place (%llu %llu)",
          (unsigned long long)f1, (unsigned long long)st.frames_played);
    int nz = 0;
    for (int i = nout - 4800; i < nout; i++) if (outl[i]) nz++;
    CHECK(nz == 0, "paused: silent (%d)", nz);
    ax_voice_ctl(&game, vh, PIN_VOICE_OP_RESUME, 0, 0);
    play(4800);
    ax_voice_state(&game, vh, &st);
    CHECK(st.state == PIN_VSTATE_PLAYING && st.frames_played > f1, "resumed");
    ax_voice_ctl(&game, vh, PIN_VOICE_OP_STOP, 0, 0);
    play(4800);
    CHECK(ax_voice_state(&game, vh, &st) == 0 && st.state == PIN_VSTATE_STOPPED, "stopped (%u)", st.state);

    // a volume change ramps: no step over 1/240 of full scale a frame
    at = nout;
    int vf = ax_play(&game, sflat, NULL);
    play(2400);
    ax_voice_ctl(&game, vf, PIN_VOICE_OP_VOLUME, 0, 10);
    play(2400);
    ax_voice_ctl(&game, vf, PIN_VOICE_OP_VOLUME, 65536, 0);
    play(2400);
    int jump = 0, s1 = -1;
    for (int i = at + 1; i < nout; i++) { if (s1 < 0 && outl[i]) s1 = i; if (s1 >= 0 && i > s1) { int d = abs(outl[i] - outl[i - 1]); if (d > jump) jump = d; } }
    CHECK(jump <= 32768 / 240 + 1, "volume ramps (max step %d)", jump);
    ax_voice_ctl(&game, vf, PIN_VOICE_OP_PAN, 32767, 0);
    play(2400);
    CHECK(abs(outl[nout - 10]) < 10 && outr[nout - 10] > 15000, "pan right (%d %d)", outl[nout - 10], outr[nout - 10]);

    // the sound goes: its voices stop, handles go stale
    CHECK(ax_sound_free(&game, sflat) == 0 && ax_play(&game, sflat, NULL) < 0, "freed sound");
    // events for sounds when asked
    lc.flags = PIN_VOICE_EVENTS;
    int ve = ax_play(&game, sb, &lc);
    play(12000);
    struct ax_event e[8];
    int n = ax_take_events(&game, e, 8), got = 0;
    for (int i = 0; i < n; i++) if (e[i].type == AX_EV_DRAINED && e[i].voice == ve && e[i].value == 0) got++;
    CHECK(got == 1, "PIN_VOICE_EVENTS: DRAINED(0) when it ends (%d)", got);
    ax_owner_gone(&game);
}

// ---- formats, rates, the one-shot buffer, limits --------------------------------
static float fl[4800 * 2];
static uint8_t u8[4800];
static int16_t sine441[44100];

static void test_formats(void)
{
    start();
    for (int i = 0; i < 4800; i++) { fl[2 * i] = 0.5f; fl[2 * i + 1] = -0.25f; u8[i] = 192; }
    struct pin_audio_fmt ff = fmt(48000, 2, AX_F32), fu = fmt(48000, 1, AX_U8);
    int a = ax_stream_play_buffer(&game, fl, sizeof fl, &ff, NULL);
    CHECK(a >= 0, "play_buffer f32");
    play(2400);
    CHECK(outl[nout - 100] == 16383 && outr[nout - 100] == -8191, "f32 -> s16 (%d %d)", outl[nout - 100], outr[nout - 100]);
    play(4800);
    struct ax_event e[8];
    int n = ax_take_events(&game, e, 8), dr = 0;
    for (int i = 0; i < n; i++) if (e[i].type == AX_EV_DRAINED && e[i].voice == a && e[i].value == 0) dr++;
    CHECK(dr == 1, "the one-shot buffer: DRAINED(0) at its end (%d)", dr);
    int b = ax_stream_play_buffer(&game, u8, sizeof u8, &fu, NULL);
    play(2400);
    CHECK(outl[nout - 100] == 16384, "u8 -> s16 (%d)", outl[nout - 100]);
    ax_voice_destroy(&game, a); ax_voice_destroy(&game, b);
    // 44.1 kHz: resampled
    for (int i = 0; i < 44100; i++) sine441[i] = (int16_t)(16000 * sin(2 * M_PI * 1000.0 * i / 44100));
    struct pin_audio_fmt m441 = fmt(44100, 1, AX_S16);
    int s = ax_sound_load(&game, sine441, sizeof sine441, &m441);
    int at = nout;
    ax_play(&game, s, NULL);
    play(24000);
    int zc = 0;
    for (int i = at + 1000; i < at + 21000; i++) if ((outl[i - 1] < 0) != (outl[i] < 0)) zc++;
    double hz = zc * 48000.0 / 2 / 20000;
    CHECK(fabs(hz - 1000) < 15, "44.1 kHz sound plays at 1 kHz (%.1f)", hz);
    // pitch 2.0: an octave up
    struct pin_voice_cfg pc = { 0 };
    pc.size = sizeof pc;
    pc.pitch = 2 << 16;
    at = nout;
    ax_play(&game, s, &pc);
    play(12000);
    zc = 0;
    for (int i = at + 500; i < at + 10500; i++) if ((outl[i - 1] < 0) != (outl[i] < 0)) zc++;
    hz = zc * 48000.0 / 2 / 10000;
    CHECK(fabs(hz - 2000) < 30, "pitch 2.0 (%.1f Hz)", hz);
    // limits: 32 voices a program (then its quietest sound voice is taken), 8 streams
    int ok = 0;
    for (int i = 0; i < 40; i++) if (ax_play(&game, s, NULL) >= 0) ok++;
    CHECK(ok == 40, "voices past the limit steal (%d of 40 started)", ok);
    int busy = 0;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) (void)i;
    struct pin_voice_state st;
    (void)st; (void)busy;
    static int16_t rings[9][2048];
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt = fmt(48000, 1, AX_S16);
    c.ring_bytes = sizeof rings[0];
    int made = 0;
    for (int i = 0; i < 9; i++) { c.ring = (uint64_t)(uintptr_t)rings[i]; if (ax_stream_create(&game, &c) >= 0) made++; }
    CHECK(made == 8, "8 streams a program (%d)", made);
    CHECK(ax_stream_create(&game2, &c) >= 0, "another program still gets one");
    c.ring = 0;
    CHECK(ax_stream_create(&game2, &c) < 0, "no ring: refused");
    CHECK(ax_voice_ctl(&game2, 0x10010, PIN_VOICE_OP_PLAY, 0, 0) < 0, "bad handle refused");
    ax_owner_gone(&game);
    ax_owner_gone(&game2);
}

// ---- load: a full mixer, per period ---------------------------------------------
static int16_t lring[8][9600];
static void test_load(void)
{
    start();
    struct pin_audio_fmt m441 = fmt(44100, 2, AX_S16);
    static int16_t st441[44100 * 2];
    for (int i = 0; i < 44100 * 2; i++) st441[i] = (int16_t)((i * 37) % 20000 - 10000);
    int *own[3] = { &game, &game2, &game3 };
    int voices = 0;
    for (int o = 0; o < 3; o++) {
        int s = ax_sound_load(own[o], st441, sizeof st441, &m441);
        struct pin_voice_cfg lc = { 0 };
        lc.size = sizeof lc; lc.flags = PIN_VOICE_LOOP; lc.volume = 2000;
        for (int k = 0; k < (o == 0 ? 24 : 32); k++) if (ax_play(own[o], s, &lc) >= 0) voices++;
    }
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt = fmt(32000, 2, AX_S16);
    c.ring_bytes = sizeof lring[0];
    int hs[8];
    for (int i = 0; i < 8; i++) { c.ring = (uint64_t)(uintptr_t)lring[i]; hs[i] = ax_stream_create(&game, &c); voices += hs[i] >= 0; }
    clock_t t0 = clock();
    int periods = 0;
    for (int k = 0; k < 500; k++) {
        for (int i = 0; i < 8; i++) { static int16_t z[1200]; ax_stream_write(&game, hs[i], z, sizeof z); }
        play(HDA_SEG_FRAMES);
        periods++;
    }
    double us = (double)(clock() - t0) / CLOCKS_PER_SEC * 1e6 / periods;
    printf("  load: %d voices (8 streams, 32 kHz / 44.1 kHz stereo): %.0f us per 4 ms period on this host\n", voices, us);
    CHECK(voices == 96, "96 voices mixed (%d)", voices);
    CHECK(us < 600, "a period mixes in well under its 4 ms (%.0f us)", us);
    ax_owner_gone(&game); ax_owner_gone(&game2); ax_owner_gone(&game3);
}

// ---- suspend: held voices are not mixed, keep their place ---------------------
static void test_hold(void)
{
    start();
    struct pin_audio_fmt m48 = fmt(48000, 1, AX_S16);
    int s = ax_sound_load(&game, hum, sizeof hum, &m48);
    struct pin_voice_cfg lc = { 0 };
    lc.size = sizeof lc; lc.flags = PIN_VOICE_LOOP;
    int h = ax_play(&game, s, &lc);
    play(4800);
    ax_owner_hold(&game, 1);
    play(9600);
    struct pin_voice_state st;
    ax_voice_state(&game, h, &st);
    uint64_t f = st.frames_played;
    play(4800);
    ax_voice_state(&game, h, &st);
    int nz = 0;
    for (int i = nout - 4800; i < nout; i++) if (outl[i]) nz++;
    CHECK(nz == 0 && st.frames_played == f, "held: silent, in place (%d)", nz);
    ax_owner_hold(&game, 0);
    play(4800);
    ax_voice_state(&game, h, &st);
    CHECK(st.frames_played > f && st.state == PIN_VSTATE_PLAYING, "un-held: plays on");
    ax_owner_gone(&game);
}

// ---- suspend to disk: snapshot, the program goes, restore, resume ---------------
static uint8_t snapbuf[65536];
static uint32_t snap_w, snap_r;
static int put(const void *d, uint64_t n) { if (snap_w + n > sizeof snapbuf) return -1; memcpy(snapbuf + snap_w, d, n); snap_w += (uint32_t)n; return 0; }
static int get(void *d, uint64_t n) { if (snap_r + n > snap_w) return -1; memcpy(d, snapbuf + snap_r, n); snap_r += (uint32_t)n; return 0; }

static void test_snapshot(void)
{
    start();
    struct pin_audio_fmt m48 = fmt(48000, 1, AX_S16);
    int s = ax_sound_load(&game, hum, sizeof hum, &m48);
    struct pin_voice_cfg lc = { 0 };
    lc.size = sizeof lc; lc.flags = PIN_VOICE_LOOP;
    int h = ax_play(&game, s, &lc);
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c; c.fmt = m48; c.ring = (uint64_t)(uintptr_t)music_ring; c.ring_bytes = sizeof music_ring; c.low_water_ms = 100;
    int ms = ax_stream_create(&game, &c);
    music_next = 0;
    feed(ms);
    play(9600);
    ax_owner_hold(&game, 1);                                   // the freeze
    struct pin_voice_state a, b;
    ax_voice_state(&game, h, &a);
    snap_w = snap_r = 0;
    CHECK(ax_snapshot(&game, put) == 0, "snapshot");
    ax_owner_gone(&game);                                      // power off / another boot
    CHECK(ax_voice_state(&game, h, &b) < 0, "gone");
    start();
    CHECK(ax_restore(&game, get) == 0, "restore: everything back");
    CHECK(ax_voice_state(&game, h, &b) == 0 && b.frames_played == a.frames_played, "same handle, same place");
    int at = nout;
    ax_owner_hold(&game, 0);                                   // the resume
    play(9600);
    int nz = 0;
    for (int i = at; i < nout; i++) if (outl[i]) nz++;
    CHECK(ax_voice_state(&game, h, &b) == 0 && b.frames_played > a.frames_played && nz > 9000, "plays on after the restore (%d)", nz);
    CHECK(ax_voice_state(&game, ms, &b) == 0 && b.state == PIN_VSTATE_PLAYING, "the stream re-primed and plays (%u)", b.state);
    ax_owner_gone(&game);
}

// ---- going at once never clicks: the kernel's faded tail ---------------------
// The largest step between neighbouring output samples from `from` on, and
// where the output first stays 0.
static int max_step(int from, int *silent_at)
{
    int m = 0;
    *silent_at = -1;
    for (int i = from; i < nout; i++) {
        int d = abs(outl[i] - outl[i - 1]);
        if (d > m) m = d;
        if (*silent_at < 0 && !outl[i]) {
            int z = 1;
            for (int k = i; k < nout && k < i + 480; k++) if (outl[k]) { z = 0; break; }
            if (z) *silent_at = i;
        }
    }
    return m;
}

static int16_t dc[24000];
static void test_tails(void)
{
    struct pin_audio_fmt m48 = fmt(48000, 1, AX_S16);
    for (int i = 0; i < 24000; i++) dc[i] = 16000;
    struct pin_voice_cfg lc = { 0 };
    lc.size = sizeof lc; lc.flags = PIN_VOICE_LOOP;
    const char *what[4] = { "destroy (sound)", "destroy (stream)", "exit", "sound freed" };
    for (int w = 0; w < 4; w++) {
        start();
        int s = ax_sound_load(&game, dc, sizeof dc, &m48), h;
        if (w == 1) {
            struct pin_stream_cfg c = { 0 };
            c.size = sizeof c; c.fmt = m48; c.ring = (uint64_t)(uintptr_t)music_ring; c.ring_bytes = sizeof music_ring;
            h = ax_stream_create(&game, &c);
            for (int i = 0; i < 48000; i++) music_ring[i] = 0;
            int16_t chunk[4800];
            for (int i = 0; i < 4800; i++) chunk[i] = 16000;
            for (int k = 0; k < 10; k++) ax_stream_write(&game, h, chunk, sizeof chunk);
        } else h = ax_play(&game, s, &lc);
        play(9600);
        int at = nout;
        CHECK(outl[at - 1] > 15000, "%s: loud before (%d)", what[w], outl[at - 1]);
        if (w == 0 || w == 1) ax_voice_destroy(&game, h);
        if (w == 2) ax_owner_gone(&game);
        if (w == 3) ax_sound_free(&game, s);
        for (int i = 0; i < 24000; i++) dc[i] = -32768;              // the program's memory is gone / reused
        for (int i = 0; i < 48000; i++) music_ring[i] = -32768;
        play(4800);
        int sil, st = max_step(at, &sil);
        CHECK(st < 400 && sil >= at && sil - at <= (int)audio_lead + 240 + 64, "%s: fades out over 5 ms after what was already mixed ahead, no click (step %d, silent after %d frames)", what[w], st, sil - at);
        if (w == 0) printf("  tail: going at once: silent %d frames later (%u of them mixed ahead before the call), largest step %d (of 16000)\n", sil - at, (unsigned)audio_lead, st);
        for (int i = 0; i < 24000; i++) dc[i] = 16000;
        ax_owner_gone(&game);
    }
    // more voices going at once than tails: the rest cut, nothing breaks
    start();
    int s = ax_sound_load(&game, dc, sizeof dc, &m48);
    for (int k = 0; k < 20; k++) { struct pin_voice_cfg q = lc; q.volume = 3000; ax_play(&game, s, &q); }
    play(4800);
    ax_owner_gone(&game);
    play(4800);
    CHECK(outl[nout - 1] == 0, "20 voices at exit: silent afterwards");
}

// ---- the overlay mute leaves background music alone (rc12, media session) ----
// game2 stands for a background instance (bgsched.c's audio_owner_unmuted).
int audio_owner_unmuted(const void *owner) { return owner == &game2; }
static void test_overlay_mute(void)
{
    start();
    struct pin_audio_fmt m48 = fmt(48000, 1, AX_S16);
    int s = ax_sound_load(&game, hum, sizeof hum, &m48);
    struct pin_voice_cfg lc = { 0 };
    lc.size = sizeof lc; lc.flags = PIN_VOICE_LOOP; lc.pan = -32768;        // the paused game: left
    ax_play(&game, s, &lc);
    struct pin_stream_cfg c = { 0 };                                         // the music: a stream, right
    c.size = sizeof c;
    c.fmt = fmt(48000, 1, AX_S16);
    c.ring = (uint64_t)(uintptr_t)music_ring;
    c.ring_bytes = sizeof music_ring;
    c.low_water_ms = 250;
    c.voice.size = sizeof c.voice;
    c.voice.pan = 32767;
    int h = ax_stream_create(&game2, &c);
    static int16_t chunk[48000];
    for (int k = 0; k < 48000; k++) chunk[k] = (int16_t)(3000 + k % 5000);
    CHECK(ax_stream_write(&game2, h, chunk, 48000) == 48000, "write");
    CHECK(ax_stream_mark(&game2, h, PIN_MARK_EVENT, 77) == 0, "mark");
    CHECK(ax_stream_write(&game2, h, chunk, 48000) == 48000, "write 2");
    play(9600);
    audio_mute(1);
    play(9600);
    int nl = 0, nr = 0;
    for (int i = nout - 4800; i < nout; i++) { nl += outl[i] != 0; nr += outr[i] != 0; }
    CHECK(nl == 0 && nr > 4000, "muted: the game is silent (%d), the background music plays (%d)", nl, nr);
    audio_mute(0);
    play(9600);
    nl = 0;
    for (int i = nout - 4800; i < nout; i++) nl += outl[i] != 0;
    CHECK(nl > 4000, "unmuted: the game is back (%d)", nl);
    struct pin_voice_state st;
    ax_voice_state(&game2, h, &st);
    CHECK(st.marks_played == 1 && st.last_mark == 77, "marks without events: %u, last %u", st.marks_played, st.last_mark);
    ax_owner_gone(&game);
    ax_owner_gone(&game2);
}

static void le(unsigned char *p, uint32_t x, int n) { for (int k = 0; k < n; k++) p[k] = (unsigned char)(x >> (k * 8)); }
static void test_file_sounds(void)
{
    unsigned char wav[44 + 800];
    memset(wav, 0, sizeof wav); memcpy(wav, "RIFF", 4); le(wav + 4, sizeof wav - 8, 4);
    memcpy(wav + 8, "WAVEfmt ", 8); le(wav + 16, 16, 4); le(wav + 20, 1, 2);
    le(wav + 22, 1, 2); le(wav + 24, 48000, 4); le(wav + 28, 96000, 4);
    le(wav + 32, 2, 2); le(wav + 34, 16, 2); memcpy(wav + 36, "data", 4); le(wav + 40, 800, 4);
    for (int k = 0; k < 400; k++) le(wav + 44 + k * 2, 6000, 2);
    struct sound_file_pcm pcm;
    CHECK(sound_file_decode(wav, sizeof wav, &pcm) == 0, "valid WAV file decodes");
    CHECK(pcm.bytes == 800 && pcm.fmt.rate == 48000 && pcm.fmt.channels == 1 && pcm.fmt.format == PIN_AUDIO_S16 && !memcmp(pcm.data, wav + 44, 800), "WAV PCM and format preserved exactly");
    free(pcm.data);
    le(wav + 20, 3, 2); le(wav + 34, 32, 2); le(wav + 32, 4, 2); le(wav + 28, 192000, 4);
    CHECK(sound_file_decode(wav, sizeof wav, &pcm) == 0 && pcm.fmt.format == PIN_AUDIO_F32, "float32 WAV supported");
    free(pcm.data);
    le(wav + 20, 1, 2); le(wav + 34, 8, 2); le(wav + 32, 1, 2); le(wav + 28, 48000, 4);
    CHECK(sound_file_decode(wav, sizeof wav, &pcm) == 0 && pcm.fmt.format == PIN_AUDIO_U8, "unsigned8 WAV supported");
    free(pcm.data);
    le(wav + 34, 16, 2); le(wav + 32, 2, 2); le(wav + 28, 96000, 4);
    for (unsigned k = 0; k < sizeof wav; k++) {
        CHECK(sound_file_decode(wav, k, &pcm) < 0, "truncated WAV rejected at %u", k);
    }
    le(wav + 40, 0xffffffffu, 4);
    CHECK(sound_file_decode(wav, sizeof wav, &pcm) < 0, "overflowing WAV chunk rejected");
    le(wav + 40, 800, 4);
    start();
    int s = ax_sound_load_file_memory(&game, wav, sizeof wav);
    CHECK(ax_owner_bytes(&game) == 800 && ax_owner_bytes(&game2) == 0, "owned PCM memory accounted per program");
    CHECK(s >= 0 && ax_play(&game2, s, 0) < 0, "file sound handles remain owner-scoped");
    memset(wav + 44, 0, 800); // caller input is disposable; the sound owns decoded PCM
    struct pin_voice_cfg c = {0}; c.flags = PIN_VOICE_LOOP;
    int v = ax_play(&game, s, &c);
    play(4800); CHECK(outl[nout - 1] > 5000, "loaded file is independent of caller buffer");
    ax_owner_hold(&game, 1); snap_w = snap_r = 0;
    CHECK(ax_snapshot(&game, put) == 0, "owned file sound snapshots PCM");
    ax_owner_gone(&game);
    CHECK(ax_owner_bytes(&game) == 0, "owner exit releases owned PCM accounting");
    // Fill freed memory before restore, detecting accidental stale-pointer reuse.
    void *trash = malloc(65536); if (trash) memset(trash, 0xa5, 65536);
    CHECK(ax_restore(&game, get) == 0, "file sound restores with original handles");
    CHECK(ax_owner_bytes(&game) == 800, "suspend restore restores owned PCM accounting");
    ax_owner_hold(&game, 0); play(4800);
    CHECK(outl[nout - 1] > 5000, "restored voice uses restored owned PCM");
    CHECK(ax_sound_free(&game, s) == 0 && ax_play(&game, s, 0) < 0, "file sound free invalidates handle");
    CHECK(ax_owner_bytes(&game) == 0, "sound free releases owned PCM accounting");
    free(trash); ax_owner_gone(&game);
    (void)v;
    FILE *f = fopen("test/audio/enc/tone.ogg", "rb");
    CHECK(f != 0, "Vorbis file fixture present");
    if (f) {
        fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
        unsigned char *d = malloc((size_t)n);
        CHECK(d && fread(d, 1, (size_t)n, f) == (size_t)n, "Vorbis file read"); fclose(f);
        CHECK(d && sound_file_decode(d, (uint32_t)n, &pcm) == 0, "Vorbis file fully decoded");
        CHECK(pcm.bytes >= 48000 * 4 && pcm.bytes < 50000 * 4 && pcm.fmt.rate == 48000 && pcm.fmt.channels == 2, "Vorbis sound decoded length and format");
        free(pcm.data); free(d);
    }
}

static void test_groups(void)
{
    start();
    static int16_t flat[1000], mix[48000 * 2];
    for (int k = 0; k < 1000; k++) flat[k] = 8000;
    struct pin_audio_fmt f = fmt(48000, 1, PIN_AUDIO_S16);
    int s = ax_sound_load(&game, flat, sizeof flat, &f);
    struct pin_voice_cfg c = {0}; c.flags = PIN_VOICE_LOOP | PIN_VOICE_GROUP_MUSIC; c.pan = -32768;
    int h = ax_play(&game, s, &c);
    c.flags = PIN_VOICE_LOOP; c.pan = 32767; int fx = ax_play(&game, s, &c);
    audio_mix(mix, 1000);
    CHECK(ax_group_set(&game, 1, PIN_AUDIO_GROUP_VOLUME, 32768, 0) == 0, "group volume accepted");
    audio_mix(mix, 1000);
    CHECK(mix[1998] == 4000 && mix[1999] == 8000, "music volume affects only its group (%d/%d)", mix[1998], mix[1999]);
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_DUCK, 32768, 0); audio_mix(mix, 1000);
    CHECK(mix[1998] == 2000 && mix[1999] == 8000, "duck multiplies group volume");
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_PAUSE, 1, 0); audio_mix(mix, 1000);
    struct pin_voice_state a, b;
    ax_voice_state(&game, h, &a); audio_mix(mix, 1000); ax_voice_state(&game, h, &b);
    CHECK(a.frames_played == b.frames_played && mix[1998] == 0 && mix[1999] == 8000, "group pause freezes only its source timeline");
    // Voices created under a paused group remain at their starting position.
    c.flags = PIN_VOICE_LOOP | PIN_VOICE_GROUP_MUSIC; c.pan = -32768;
    int future = ax_play(&game, s, &c); ax_voice_state(&game, future, &a);
    audio_mix(mix, 1000); ax_voice_state(&game, future, &b);
    CHECK(a.frames_played == b.frames_played, "future voices inherit group pause");
    ax_voice_ctl(&game, future, PIN_VOICE_OP_PAUSE, 0, 0);
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_PAUSE, 0, 0); audio_mix(mix, 1000);
    ax_voice_state(&game, future, &b);
    CHECK(b.state == PIN_VSTATE_PAUSED && mix[1998] == 2000, "group resume preserves individual pause and prior gain");
    ax_voice_ctl(&game, fx, PIN_VOICE_OP_STOP, 0, 0); audio_mix(mix, 1000);
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_VOLUME, 65536, 0);
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_DUCK, 65536, 0); audio_mix(mix, 1000);
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_VOLUME, 0, 2000);
    audio_mix(mix, 48000); CHECK(abs(mix[95998] - 4000) <= 1, "two-second ramp has correct halfway gain");
    audio_mix(mix, 48000); CHECK(mix[95998] == 0, "long group ramp reaches exact endpoint");
    ax_group_set(&game, 1, PIN_AUDIO_GROUP_VOLUME, 32768, 0); audio_mix(mix, 1000);
    // Snapshot carries group configuration even after the sound is recreated.
    ax_owner_hold(&game, 1); snap_w = snap_r = 0;
    CHECK(ax_snapshot(&game, put) == 0, "groups snapshot"); ax_owner_gone(&game);
    CHECK(ax_restore(&game, get) == 0, "groups restore"); ax_owner_hold(&game, 0); audio_mix(mix, 1000);
    CHECK(mix[1998] == 4000, "group gain survives suspend");
    int other = ax_sound_load(&game2, flat, sizeof flat, &f); int v2 = ax_play(&game2, other, &c);
    ax_owner_hold(&game, 1); audio_mix(mix, 1000);
    CHECK(mix[1998] == 8000, "other owner has independent default groups");
    CHECK(ax_group_set(&game, 4, 1, 0, 0) == PIN_E_INVAL && ax_group_set(&game, 0, 9, 0, 0) == PIN_E_INVAL &&
          ax_group_set(&game, 0, PIN_AUDIO_GROUP_PAUSE, 2, 0) == PIN_E_INVAL &&
          ax_group_set(&game, 0, PIN_AUDIO_GROUP_VOLUME, 65537, 0) == PIN_E_INVAL &&
          ax_group_set(&game, 0, PIN_AUDIO_GROUP_VOLUME, 0, 60001) == PIN_E_INVAL, "invalid group operations rejected");
    (void)v2; ax_owner_gone(&game); ax_owner_gone(&game2);
}

static void test_echo(void)
{
    start();
    static int16_t impulse[2000], mix[50002 * 2], reference[20000 * 2];
    memset(impulse, 0, sizeof impulse); impulse[1000] = 8000;
    struct pin_audio_fmt f = fmt(48000, 1, PIN_AUDIO_S16);
    struct pin_voice_cfg c = {0}; c.flags = PIN_VOICE_PAUSED | PIN_VOICE_EVENTS; c.effect = PIN_AUDIO_EFFECT_ECHO;
    int s = ax_sound_load(&game, impulse, sizeof impulse, &f), h = ax_play(&game, s, &c);
    CHECK(h >= 0 && ax_owner_bytes(&game) == sizeof(struct audio_echo), "echo allocation accounted to its owner");
    ax_voice_ctl(&game, h, PIN_VOICE_OP_RESUME, 0, 0); audio_mix(mix, 50002);
    CHECK(mix[1000 * 2] == 8000 && mix[13000 * 2] == 4000 && mix[25000 * 2] == 1000 && mix[37000 * 2] == 250 && mix[49000 * 2] == 62,
          "echo has250ms delay, half wet and quarter feedback (%d/%d/%d/%d/%d)",mix[2000],mix[26000],mix[50000],mix[74000],mix[98000]);
    struct pin_voice_state state;
    CHECK(ax_voice_state(&game, h, &state) == 0 && state.state == PIN_VSTATE_STOPPED && state.frames_played == 2000, "one-shot echo tail is bounded without advancing source position");
    ax_voice_destroy(&game, h); CHECK(ax_owner_bytes(&game) == 0, "destroy releases effect memory");
    h = ax_play(&game, s, &c); ax_voice_ctl(&game, h, PIN_VOICE_OP_RESUME, 0, 0); audio_mix(mix, 6000);
    ax_owner_hold(&game, 1); snap_w = snap_r = 0;
    CHECK(ax_snapshot(&game, put) == 0, "echo snapshots delay history and tail position");
    ax_owner_hold(&game, 0); audio_mix(reference, 20000); ax_owner_gone(&game);
    CHECK(ax_restore(&game, get) == 0, "echo state restored");
    ax_owner_hold(&game, 0); audio_mix(mix, 20000);
    CHECK(!memcmp(mix, reference, sizeof reference), "echo continuation is sample-exact across suspend");
    CHECK(ax_owner_bytes(&game) == sizeof(struct audio_echo), "restored effect ownership accounted");
    ax_owner_gone(&game); CHECK(ax_owner_bytes(&game) == 0, "owner exit releases effect buffers");
    // A whole-buffer stream keeps its effect tail before the final DRAINED.
    start(); static int16_t ring[4096] __attribute__((aligned(16)));
    struct pin_stream_cfg cfg = {0}; cfg.size = sizeof cfg; cfg.fmt = f;
    cfg.ring = (uint64_t)(uintptr_t)ring; cfg.ring_bytes = sizeof ring; cfg.voice = c;
    h = ax_stream_create(&game, &cfg);
    CHECK(h >= 0 && ax_stream_write(&game, h, impulse, sizeof impulse) == sizeof impulse && ax_stream_end(&game, h) == 0, "PCM stream accepts echo");
    ax_voice_ctl(&game, h, PIN_VOICE_OP_RESUME, 0, 0); play(96000);
    int peak = 0; for (int k = 1; k < 5000; k++) if (outl[k] > outl[peak]) peak = k;
    CHECK(outl[peak] == 8000 && outl[peak + AUDIO_ECHO_DELAY] == 4000, "stream echo remains continuous after dry PCM ends");
    CHECK(ax_voice_state(&game, h, &state) == 0 && state.state == PIN_VSTATE_DRAINED, "stream drains after bounded echo tail");
    ax_owner_gone(&game);
    c.effect = 2; s = ax_sound_load(&game, impulse, sizeof impulse, &f);
    CHECK(ax_play(&game, s, &c) == PIN_E_NOTSUP, "unknown effect rejected"); ax_owner_gone(&game);
    start();
    static int owners[3]; f.rate = 44100; c.flags = PIN_VOICE_LOOP; c.effect = PIN_AUDIO_EFFECT_ECHO;
    for (int k = 0; k < 3; k++) {
        int sample = ax_sound_load(&owners[k], impulse, sizeof impulse, &f);
        for (int n = 0; n < 32; n++) CHECK(ax_play(&owners[k], sample, &c) >= 0, "96 echo voices allocate within normal voice limits");
    }
    clock_t begin = clock();
    for (int k = 0; k < 500; k++) audio_mix(mix, 192);
    double us = (double)(clock() - begin) * 1000000 / CLOCKS_PER_SEC / 500;
    printf("  echo load:96 HQ voices %.0f us per4ms period\n", us);
    CHECK(us < 600, "96 echo/HQ voices keep the600us mixer budget (%.0f)", us);
    for (int k = 0; k < 3; k++) ax_owner_gone(&owners[k]);
}

int main(void)
{
    audio_init();
    test_music_on_need();
    test_run_out();
    test_sounds();
    test_formats();
    test_load();
    test_hold();
    test_snapshot();
    test_tails();
    test_overlay_mute();
    test_file_sounds();
    test_groups();
    test_echo();
    printf(fails ? "streams_test: %d FAILED\n" : "streams_test: all passed\n", fails);
    return fails != 0;
}
