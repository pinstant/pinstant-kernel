// streams_smp_test.c - the programs' audio (audio.c ax_*) with the mixer on
// "core 0" and the game on "core 1" (two threads), AUDIO_LOCK the real
// spinlock (L_AUD, spin.c HOST build). The game keeps a music stream fed
// (panned left), fires sound effects and pauses / resumes / re-creates
// voices (panned right) while the mixer pumps period after period. Checks:
// the music on the left is the written ramp in order (restarts only after
// silence), the handles stay consistent, no lock-order violations.
// test/audio/build.sh. GPL-2.0-or-later.
//
// x86 is more strongly ordered than the A72: this proves the locking logic
// (exclusion, what runs unlocked), not the barriers.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../src/kernel/audio.h"
#include "../../src/kernel/hdmi_audio.h"
#include "../../src/kernel/spin.h"

#ifdef _WIN32
#include <windows.h>
typedef HANDLE thr_t;
static DWORD WINAPI tramp(LPVOID a) { void (**f)(void) = a; (*f)(); return 0; }
static thr_t thr_start(void (**f)(void)) { return CreateThread(NULL, 0, tramp, f, 0, NULL); }
static void thr_join(thr_t t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
static void relax(void) { SwitchToThread(); }
#else
#include <pthread.h>
#include <sched.h>
typedef pthread_t thr_t;
static void *tramp(void *a) { void (**f)(void) = a; (*f)(); return NULL; }
static thr_t thr_start(void (**f)(void)) { pthread_t t; pthread_create(&t, NULL, tramp, f); return t; }
static void thr_join(thr_t t) { pthread_join(t, NULL); }
static void relax(void) { sched_yield(); }
#endif

extern unsigned host_hda_pos;
const uint32_t *host_hda_ring(void);
void dbg_log(const char *s) { (void)s; }
void dbg_logdec(const char *a, long v) { (void)a; (void)v; }
void dbg_loghex(const char *a, unsigned long v) { (void)a; (void)v; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define PERIODS 20000                     // 80 s of audio
static volatile int done, periods;
static int game;
static int16_t music_ring[48000];         // 1 s mono
static int16_t fx[4800], hum[9600];
static long bad, restarts, played_music;

static void mixer(void)                   // core 0: the DMA period interrupt
{
    spin_host_core = 0;
    const uint32_t *ring = host_hda_ring();
    unsigned pos = 0;
    int prev = 0;
    for (int k = 0; k < PERIODS; k++) {
        host_hda_pos = pos % HDA_RING_FRAMES;
        audio_pump();
        for (int i = 0; i < HDA_SEG_FRAMES; i++) {          // what the DMA plays this period: the left channel
            int s = (int16_t)(ring[2 * ((pos + (unsigned)i) % HDA_RING_FRAMES)] >> 12);
            if (s) {
                played_music++;
                int want = prev + 1 > 20999 ? 1000 : prev + 1;
                if (prev && s != want) {
                    // a fade (run-out) scales the last 2 ms; anything else is a fault
                    if (abs(s) < abs(prev)) { /* fading */ }
                    else { if (bad < 12) printf("    bad at period %d i %d: prev %d s %d\n", k, i, prev, s); bad++; }
                }
                if (!prev) restarts++;
            }
            prev = s;
        }
        pos += HDA_SEG_FRAMES;
        __atomic_store_n(&periods, k + 1, __ATOMIC_RELEASE);
        for (int y = 0; y < 3; y++) relax();
    }
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
}

static unsigned next;
static void feed(int h)
{
    static int16_t chunk[2400];
    for (;;) {
        for (int i = 0; i < 2400; i++) chunk[i] = (int16_t)(1000 + (next + (unsigned)i) % 20000);
        int64_t r = ax_stream_write(&game, h, chunk, sizeof chunk);
        if (r <= 0) return;
        next += (unsigned)(r / 2);
        if (r < (int64_t)sizeof chunk) return;
    }
}

static void gamethr(void)                 // core 1: the program
{
    spin_host_core = 1;
    struct pin_audio_fmt m = { 48000, 1, AX_S16, { 0, 0 } };
    int sfx = ax_sound_load(&game, fx, sizeof fx, &m), shum = ax_sound_load(&game, hum, sizeof hum, &m);
    struct pin_stream_cfg c = { 0 };
    c.size = sizeof c;
    c.fmt = m;
    c.ring = (uint64_t)(uintptr_t)music_ring;
    c.ring_bytes = sizeof music_ring;
    c.low_water_ms = 300;
    c.voice.pan = -32768;                                    // music: left only
    int mus = ax_stream_create(&game, &c);
    CHECK(sfx >= 0 && shum >= 0 && mus >= 0, "setup %d %d %d", sfx, shum, mus);
    struct pin_voice_cfg right = { 0 };
    right.size = sizeof right;
    right.pan = 32767;
    struct pin_voice_cfg loop = right;
    loop.flags = PIN_VOICE_LOOP;
    int hv = ax_play(&game, shum, &loop);
    unsigned seed = 7;
    long ops = 0, needs = 0, drains = 0, stale = 0;
    while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
        struct ax_event e[16];
        int n = ax_take_events(&game, e, 16);
        for (int i = 0; i < n; i++) {
            if (e[i].voice == mus && e[i].type == AX_EV_NEED) { needs++; feed(mus); }
            if (e[i].voice == mus && e[i].type == AX_EV_DRAINED) { drains++; feed(mus); ax_voice_ctl(&game, mus, PIN_VOICE_OP_PLAY, 0, 0); }
        }
        seed = seed * 1103515245u + 12345u;
        switch ((seed >> 16) % 8) {
        case 0: ax_play(&game, sfx, &right); break;
        case 1: ax_voice_ctl(&game, hv, (seed >> 20) & 1 ? PIN_VOICE_OP_PAUSE : PIN_VOICE_OP_RESUME, 0, 0); break;
        case 2: ax_voice_ctl(&game, hv, PIN_VOICE_OP_VOLUME, (int)((seed >> 8) % 65536), 5); break;
        case 3: {                                            // a short-lived second stream (right)
            static int16_t r2[4096];
            struct pin_stream_cfg c2 = c;
            c2.ring = (uint64_t)(uintptr_t)r2; c2.ring_bytes = sizeof r2; c2.voice.pan = 32767; c2.low_water_ms = 0;
            int h2 = ax_stream_create(&game, &c2);
            if (h2 >= 0) { ax_stream_write(&game, h2, fx, 2048); ax_stream_end(&game, h2); ax_voice_destroy(&game, h2); }
            break;
        }
        case 4: { struct pin_voice_state st; if (ax_voice_state(&game, mus, &st) < 0) stale++; else if (st.queued_bytes > sizeof music_ring) stale++; break; }
        default: break;
        }
        ops++;
        if ((seed >> 24) % 4 == 0) feed(mus);                // also top up between NEEDs, like a busy game
        relax();
    }
    printf("  game: %ld ops, %ld NEED, %ld DRAINED (run-outs while the threads raced)\n", ops, needs, drains);
    CHECK(stale == 0, "music handle consistent (%ld)", stale);
    ax_owner_gone(&game);
}

int main(void)
{
    for (int i = 0; i < 4800; i++) fx[i] = (int16_t)(((i / 20) & 1) ? 6000 : -6000);
    for (int i = 0; i < 9600; i++) hum[i] = (int16_t)((i % 96) * 100 - 4800);
    spin_host_core = 0;
    host_hda_pos = 0;
    audio_init();
    audio_lead = AUDIO_LEAD_IRQ_FRAMES;
    audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
    spin_go_live();
    static void (*fa)(void) = mixer, (*fb)(void) = gamethr;
    thr_t a = thr_start(&fa), b = thr_start(&fb);
    thr_join(a);
    thr_join(b);
    char j[1024];
    spin_json(j, sizeof j);
    const char *vi = strstr(j, "\"violations\":");
    int viol = vi ? atoi(vi + 13) : -1;
    const char *au = strstr(j, "\"aud\":");
    printf("  %d periods, music %.1f s, %ld restarts, %ld bad samples; lock %.60s; violations %d\n",
           PERIODS, played_music / 48000.0, restarts, bad, au ? au : "?", viol);
    CHECK(bad == 0, "music in order on the left while the game raced the mixer (%ld bad)", bad);
    CHECK(played_music > 48000L * 40, "music played most of the time (%.1f s of 80)", played_music / 48000.0);
    CHECK(viol == 0, "no lock-order violations (%d)", viol);
    printf(fails ? "streams_smp_test: %d FAILED\n" : "streams_smp_test: all passed\n", fails);
    return fails != 0;
}
