// audio.c - kernel sound mixer (see audio.h). GPL-2.0-or-later.
//
// Output: 48 kHz stereo s16, written AUDIO_LEAD_FRAMES ahead of the HDMI DMA
// read position by audio_pump() (no interrupts in this kernel). Voices are
// resampled with 16.16 fixed-point linear interpolation; gains are 8.8
// fixed point. A master gain ramps towards its target (mute/unmute, master
// volume changes) over ~5 ms so changes never click.
//
// Handle voices (agent H, docs/audio-streams.md): above the kernel's own
// voices, programs get sounds (PCM in their memory, played by any number of
// voices) and streams (a ring in their memory, any format and size, with a
// low-water event and a clean, faded stop when it runs out). Every voice
// ramps its gain (volume, pan, pause, stop: >= 5 ms). Events are bits the
// mixer sets (atomically: it may run on core 0 or in its interrupt); the
// program's core turns them into PIN_EV_AUDIO_* (audio_take_events).

#include "audio.h"
#include "audio_monitor.h"
_Static_assert(AUDIO_RATE == AUDIO_MONITOR_RATE, "viewer PCM rate must match final output");
// Optional in focused host mixer tests; production links audio_monitor.c.
extern void audio_monitor_push(const int16_t *,uint32_t,uint64_t,uint32_t) __attribute__((weak));
extern void audio_monitor_gap(void) __attribute__((weak));
// Music visualisers' tap (audio_viz.c, MUSIC-VIZ-PLAN.md 2.2): the same played frames, with the
// master gain to undo. Weak for focused host mixer tests, like the monitor.
extern void audio_viz_push(const int16_t *,uint32_t,uint64_t,uint32_t,int) __attribute__((weak));
#include "audenc.h"
#include "soundfile.h"
#include "audio_echo.h"
#include "audio_filter.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#if defined(__aarch64__) && !defined(HOST)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <emmintrin.h>
#endif
#include "audio_sinc.inc"
#if !defined(HOST) || defined(AUDIO_HOST_SMP)
#include "spin.h"                  // agent F hook (SMP stage 2); AUDIO_HOST_SMP: the threaded host test
#endif
#ifndef HOST
#include "chore.h"
#endif
#ifndef HOST
#include "mb.h"
#endif
#include "hdmi_audio.h"
#include "sine.h"
#include "uisnd.h"
#include "dbg.h"
#ifndef HOST
#include "kernel.h"
#endif

enum { V_FREE, V_STREAM, V_SAMPLE, V_TONE };

struct voice {
    int      type;
    uint32_t rate, channels, step;      // step = rate * 65536 / 48000 (x pitch)
    uint32_t frac;                      // 16-bit fraction of the source position
    int16_t hq_history[16][2];          // consumed stream frames, safe from ring overwrite
    uint32_t hq_at, hq_have;
    int      gl, gr;                    // target gains 0..65536 per side
    int      cl, cr;                    // current gains: ramp towards gl, gr by gstep a frame
    int      gstep;
    int      vol, pan;                  // 0..65536, -32768..32767
    // the source: a stream's ring or a sample's data
    const uint8_t *src;
    uint32_t nframes;                   // ring size / sample length, frames
    uint32_t fmt, bpf;                  // AX_S16 / AX_F32 / AX_U8; bytes per frame
    // V_STREAM
    uint32_t head, tail;                // absolute frame counters (wrap ok; % nframes in the ring)
    uint64_t end_abs;                   // ring frame after the last one mixed (0 = never)
    int      starved;                   // ran dry since its last write (the next one is a join or a gap)
    // Paced streams (apps' audio_open): a jitter buffer. The stream starts,
    // and restarts after a real gap, only once `prime` frames are queued, and
    // its speed follows the fill level by up to 0.3 % so a producer at
    // 59.94 frames/s against the 48 kHz clock neither drains nor floods it.
    int      paced, priming, topup;     // topup: keeps less than the threshold queued (paces itself: no speed change)
    uint32_t prime, cap;                // start threshold; the app's queue limit (0 = none)
    uint32_t extra, calm;               // cushion beyond two writes (grows on gaps); pumps since the last gap
    uint64_t prime_since;               // ring frame when priming got its first data (0 = none yet)
    uint32_t avg_write;                 // frames per write, x16 (EWMA)
    uint32_t base_step;
    int32_t  lvl_avg;                   // frames buffered (queue + ring ahead), x16 (EWMA)
    uint32_t s_gaps, s_lvl_min, s_lvl_n;    // per summary: gaps, lowest level, samples
    uint64_t s_lvl_sum;
    uint64_t offered_frames, accepted_frames;
    uint32_t short_writes, partial_fills, joins, late_gaps;
    char     name[24];
    uint32_t prime_fixed;               // RESUME streams: start / re-prime level (0 = from the writes)
    // V_SAMPLE
    uint32_t pos;
    int      loop;
    uint32_t loop_start, loop_end;
    // V_TONE
    union { // handle voices never use the kernel tone oscillator
        struct { uint32_t phase, dphase, left, total, wait; };
        struct { int32_t group_l0, group_r0; uint32_t group_at, group_total, group_unused; };
    };
    // all voices
    int      state;                     // AXS_* (kernel voices: always AXS_PLAYING)
    // handle voices (index >= AUDIO_KVOICES)
    const void *owner;
    uint16_t gen;                       // handle generation (bumped at every allocation)
    int      sound;                     // sound slot it plays, -1 = a stream
    uint32_t vflags;                    // PIN_VOICE_* | PIN_STREAM_*
    int      after;                     // when the gain ramp reaches 0: AXA_PAUSE / AXA_STOP
    int      ended, fading;             // no more data coming; the last 2 ms are fading out
    uint32_t fade_left, fade_total;     // output frames
    uint32_t low, start;                // low-water / start level, output frames
    int      need_armed;
    uint32_t evbits;                    // AXE_* (atomic)
    uint32_t underruns;
    uint64_t played;                    // source frames mixed
    uint32_t pitch;                     // 16.16
    int      held;                      // its program is paused / suspended: not mixed
    // streams: markers (audio_stream_mark) by PCM frame; rate changes of an encoded stream
    struct aenc *enc;                   // an encoded stream: its decoder, compressed ring, PCM (kernel)
    struct { uint32_t at, kind, id, rate; } pm[8];
    int      npm;
    uint32_t fired[4];                  // marker ids played since the last ax_take_events
    int      nfired;
    uint32_t marks_played, last_mark;   // pin_voice_state (rc12): markers without events
    // the owner filter (docs/audio-filter.md): off unless its program is muffled or shut
    struct ax_flt flt;
    uint64_t flt_seen;                  // flt_now when it was last mixed (0 = take the owner's position)
    const void *fown;                   // kernel PCM streams (audio_open): the program to filter them with
};

enum { AXS_STOPPED, AXS_STARTING, AXS_PLAYING, AXS_PAUSED, AXS_DRAINED };   // = PIN_VSTATE_*
enum { AXA_NONE, AXA_PAUSE, AXA_STOP, AXA_GROUP_PAUSE };
#define AX_GROUP_HELD (1u << 31)       // internal: preserve the voice's individual playing/paused state
static int voice_held(const struct voice *p) { return p->held || (p->vflags & AX_GROUP_HELD); }
struct group_values { uint32_t volume[4], duck[4], paused[4]; };
struct owner_groups { const void *owner; struct group_values values; };
#define AX_GROUP_OWNERS 16            // more than the six simultaneously loaded program slots
static struct owner_groups group_owners[AX_GROUP_OWNERS];
static struct group_values *owner_groups(const void *owner, int create)
{
    if (!owner) return 0;
    int slot = -1;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) {
        if (group_owners[i].owner == owner) return &group_owners[i].values;
        if (!group_owners[i].owner && slot < 0) slot = i;
    }
    if (!create || slot < 0) return 0;
    struct owner_groups *g = &group_owners[slot];
    g->owner = owner;
    for (int i = 0; i < 4; i++) { g->values.volume[i] = g->values.duck[i] = 65536; g->values.paused[i] = 0; }
    return &g->values;
}

// ---- the owner filter: per program targets (docs/audio-filter.md) ---------
// Every voice carries its own filter (audio_filter.h): one program's audio is
// mixed at two ring positions (late_mix and the written-ahead block), so one
// filter per program could not be right. A program has a target (open,
// muffled, shut) and a ramp on the mixer's clock; a voice follows it in its
// own played frames while it sounds, and takes the program's position when
// it starts or comes back after a silence.
struct flt_owner {
    const void *owner;                  // 0 = free
    uint8_t  mode, exempt;              // AX_FILTER_*; exempt: never muffled or shut (media programs)
    int32_t  pos0, g0, pos1, g1;        // the ramp: from / to (cutoff position, gain Q16)
    uint64_t t0;                        // flt_now at its start
    uint32_t total;                     // frames
};
static struct flt_owner flt_owners[AX_GROUP_OWNERS];
#define FLT_STALE 2400                  // 50 ms not mixed: the voice was silent, its ramp position is old
static uint64_t flt_now = 2 * FLT_STALE;    // frames: the DMA clock (host mixing without hardware: frames mixed)
static uint32_t flt_hz = AX_FILTER_DEF_HZ, flt_gain_q12 = AX_FILTER_DEF_GAIN_Q12, flt_ramp_ms = AX_FILTER_DEF_RAMP_MS;
static struct { uint64_t frames, ticks, calls; } flt_stat;
// Policy outside the mixer (audio_filter_ctl.c). Weak: host tests.
int  audio_filter_policy_exempt(const void *owner) __attribute__((weak));
void audio_filter_settings_apply(void) __attribute__((weak));

static struct flt_owner *flt_owner_find(const void *owner, int create)
{
    if (!owner) return 0;
    int slot = -1;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) {
        if (flt_owners[i].owner == owner) return &flt_owners[i];
        if (!flt_owners[i].owner && slot < 0) slot = i;
    }
    if (!create || slot < 0) return 0;
    struct flt_owner *o = &flt_owners[slot];
    *o = (struct flt_owner){ 0 };
    o->owner = owner;
    o->pos0 = o->pos1 = FLT_POS_MAX; o->g0 = o->g1 = FLT_GAIN_ONE;
    return o;
}
// Where the program's ramp is now; -> frames left.
static uint32_t flt_owner_now(const struct flt_owner *o, int32_t *pos, int32_t *gain)
{
    uint64_t e = flt_now - o->t0;
    if (e >= o->total) { *pos = o->pos1; *gain = o->g1; return 0; }
    *pos = o->pos0 + (int32_t)((int64_t)(o->pos1 - o->pos0) * (int64_t)e / o->total);
    *gain = o->g0 + (int32_t)((int64_t)(o->g1 - o->g0) * (int64_t)e / o->total);
    return o->total - (uint32_t)e;
}
static void flt_mode_target(uint32_t mode, int32_t *pos, int32_t *gain)
{
    if (mode == AX_FILTER_MUFFLED) { *pos = flt_pos_of_hz(flt_hz); *gain = (int32_t)flt_gain_q12 << 4; }
    else if (mode == AX_FILTER_CLOSED) { *pos = 0; *gain = 0; }
    else { *pos = FLT_POS_MAX; *gain = FLT_GAIN_ONE; }
}
// Open again and done ramping: the entry is no longer needed.
static void flt_owners_tidy(void)
{
    for (int i = 0; i < AX_GROUP_OWNERS; i++) {
        struct flt_owner *o = &flt_owners[i];
        if (o->owner && o->mode == AX_FILTER_OPEN && !o->exempt && flt_now - o->t0 >= o->total) o->owner = 0;
    }
}
#define AXE_NEED    1u
#define AXE_DRAINED 2u
#define AXE_EARLY   4u                  // DRAINED by running dry (value 1)
#define AXE_MARK    8u                  // a marker was played (fired[])
#define FADE_OUT    96                  // 2 ms: the faded tail of a stream that ends
#define RAMP_MIN    240                 // 5 ms: the shortest gain ramp

// Tails: when a playing handle voice goes at once (destroy, exit, stolen,
// its sound freed), its next 5 ms are rendered into kernel memory and play
// out from here with a fade, so it never clicks and its ring / PCM may be
// freed straight away. They sit after the handle voices.
#define AX_TAILS    8
#define TAIL_FRAMES RAMP_MIN
#define AUDIO_ALLV  (AUDIO_VOICES + AX_TAILS)
static struct voice v[AUDIO_ALLV];
#define AX_FX_SHIFT 22
#define AX_FX_MASK (127u << AX_FX_SHIFT)
static struct { const void *owner; struct audio_echo *echo; } effects[128];
static struct audio_echo *echo_of(const struct voice *p) { return effects[(p->vflags & AX_FX_MASK) >> AX_FX_SHIFT].echo; }
static int echo_tail(const struct voice *p) { struct audio_echo *e = echo_of(p); return e && e->tailing; }
static void echo_drop(struct voice *p)
{
    unsigned k = (p->vflags & AX_FX_MASK) >> AX_FX_SHIFT;
    if (k) { free(effects[k].echo); effects[k].echo = 0; effects[k].owner = 0; }
    p->vflags &= ~AX_FX_MASK;
}
static int echo_adopt(struct voice *p, struct audio_echo *echo)
{
    if (!echo) return 0;
    for (unsigned k = 1; k < 128; k++) if (!effects[k].echo) {
        effects[k].echo = echo; effects[k].owner = p->owner;
        p->vflags = (p->vflags & ~AX_FX_MASK) | (k << AX_FX_SHIFT);
        return 0;
    }
    return PIN_E_NOMEM;
}
static void echo_clear(struct voice *p) { struct audio_echo *e = echo_of(p); if (e) memset(e, 0, sizeof *e); }
static int16_t tail_mem[AX_TAILS][TAIL_FRAMES * 2];

// Encoded streams (stage 5): the program's ring holds compressed bytes; core 0
// decodes them (audenc.c) into this PCM ring, which the voice plays.
#define ENC_PCM_FRAMES 65536            // stereo s16: 1.36 s at 48 kHz
#define ENC_STREAMS    4                // at once, system-wide (~360 KB of kernel memory each)
struct aenc {
    struct enc *dec;
    const uint8_t *cring;               // the program's memory
    uint32_t csize;
    uint64_t chead, ctail;              // compressed bytes (absolute)
    int      cend;                      // audio_stream_end: nothing more comes
    struct { uint64_t at; uint32_t kind, id; } cm[8];   // markers by compressed byte
    int      ncm;
    uint32_t rate;                      // of the track being decoded
    uint64_t used_bytes, out_frames;    // bytes per output frame (the NEED estimate)
    int16_t  pcm[ENC_PCM_FRAMES * 2];
};
static int16_t stream_mem[AUDIO_STREAMS][AUDIO_STREAM_FRAMES * 2];

// sounds: PCM in a program's memory (or the kernel's), played by voices
struct sound {
    const void *owner;                  // 0 = free
    uint16_t gen;
    const uint8_t *data;
    uint32_t frames, rate, channels, fmt, bpf;
    uint32_t owned_bytes;               // file sounds own PCM; ordinary sound_load borrows
};
static struct sound snd[AX_SOUNDS];

static int master = AUDIO_VOL_MAX, muted;
// Voices of these owners are not silenced by audio_mute (the overlay / modal
// pause): background instances playing music (bgsched.c). Weak: host tests.
int audio_owner_unmuted(const void *owner) __attribute__((weak));
static int gain_cur = 0;                // 0..65536, ramps to gain target
static int hw;
static uint64_t abs_pos, wr_abs;        // frames: DMA position / written up to
static unsigned last_pos;

static const void *flt_who(const struct voice *p) { return p->owner ? p->owner : p->fown; }
// Does the voice put out sound now? (A voice that does ramps in its own
// frames; one that does not takes the program's position when it returns.)
static int flt_sounding(const struct voice *p)
{
    if (p->type == V_FREE || p->state != AXS_PLAYING || voice_held(p)) return 0;
    if (p->type == V_STREAM) return !p->priming && (p->tail != p->head || p->end_abs > abs_pos || echo_tail(p));
    return 1;
}
// A voice that starts, restarts or was silent: at the program's position, no history.
static void flt_resync(struct voice *p)
{
    struct flt_owner *o = flt_owner_find(flt_who(p), 0);
    p->flt_seen = flt_now;
    if (!o) { p->flt = (struct ax_flt){ 0 }; return; }
    int32_t pos, gain;
    uint32_t left = flt_owner_now(o, &pos, &gain);
    flt_snap(&p->flt, pos, gain);
    if (left) flt_target(&p->flt, o->pos1, o->g1, left);
}
static void flt_retarget(struct voice *p, int32_t pos, int32_t gain, uint32_t frames)
{
    flt_target(&p->flt, pos, gain, frames);
    p->flt_seen = flt_sounding(p) ? flt_now : 0;
}
static uint32_t underruns, pumps;
// Steady-state diagnostics (periodic "audio: steady" log line): stream_gaps =
// a stream ran dry and the DMA caught up with its audio (audible gap);
// stream_joins = a drained stream was refilled in time and continued
// seamlessly; pos_glitches = implausible DMA position reads ignored.
static uint32_t stream_gaps, stream_joins, pos_glitches;
static uint64_t gap_max, sum_t, sum_pos;    // longest time between pumps (ticks); last summary
static uint64_t last_t, init_t;
static int summary_done;
// Allocated only by an explicit paired developer request. Capture is bounded
// and copies already-present PCM; it never writes storage from an IRQ.
static struct {
    uint8_t *input, *output;
    struct audio_capture_info info;
} capture;

// ---- interrupt safety ------------------------------------------------------
// With the timer refill on (audio_timer_start, from bgsched_init), the
// mixer also runs from an interrupt (audio_timer_irq) every AUDIO_IRQ_US,
// between any two instructions of the main thread. Every public entry point
// masks IRQs for its duration (AUDIO_LOCK), so the interrupt never finds the
// voices or the ring half-updated. Nesting is fine: the saved DAIF comes back.
#if defined(HOST) && !defined(AUDIO_HOST_SMP)
#define AUDIO_LOCK do { } while (0)
#else
// agent F hook (SMP stage 2, docs/smp.md): with SMP live the mixer runs on
// core 0 (its interrupt and the chore loop) while games call in from core 1,
// so masking IRQs isn't enough: L_AUD as well. Nested AUDIO_LOCKs on one
// core only mask (the outer one holds the lock). Before SMP is live (and in
// every USE_SMP < 2 build) this is exactly the DAIF mask it was.
struct a_hold { uint64_t daif; int took; };
static inline struct a_hold a_lock(void)
{
    struct a_hold h;
    h.daif = spin_irq_save();
    h.took = !spin_held_by_me(L_AUD);
    if (h.took) spin_lock(L_AUD);
    return h;
}
static inline void a_unlock(struct a_hold *h)
{
    if (h->took) spin_unlock(L_AUD);
    spin_irq_restore(h->daif);
}
#define AUDIO_LOCK struct a_hold audio_lock_ __attribute__((cleanup(a_unlock), unused)) = a_lock()
#endif
// Frames written ahead of the DMA: AUDIO_LEAD_FRAMES while only the frame
// loop pumps (its gaps reach ~50 ms), AUDIO_LEAD_IRQ_FRAMES while the timer
// refill runs. Host tests may change it.
uint32_t audio_lead = AUDIO_LEAD_FRAMES;
// How far ahead of the DMA a stream's samples are mixed (0 = up to the lead,
// with everything else). A stream is a FIFO the program fills: everything
// mixed ahead adds to its latency, and the shell's UI sounds (mixed into its
// one stream, TARGET 33 ms queued) waited behind the whole lead - the
// "minor lag" on the dashboard. With the 2 ms timer refill streams are mixed
// only AUDIO_STREAM_AHEAD_FRAMES (16 ms) ahead, on top of the rest (late_mix).
uint32_t audio_stream_ahead;
static int irq_mode;                    // the timer refill is on
static uint32_t irq_refills, irq_stalls;
static uint64_t last_irq_t, irq_ticks, irq_ticks_max;   // time spent in the refill (per summary)

#ifdef HOST
static uint64_t now_ticks(void) { return 0; }
static uint64_t tick_hz(void) { return 1; }
#else
static uint64_t now_ticks(void) { return read_cntpct(); }
static uint64_t tick_hz(void) { return read_cntfrq(); }
#endif

// Target gains from vol (0..65536) and pan (-32768..32767). Balance law:
// centre = unity on both sides, full pan silences the other.
// The OS's volume for one program (volume keys, volkeys.c): a gain on
// everything it plays, its own voices and the kernel streams it feeds
// (audio_open). Unity unless the user turned that program down or muted it.
struct osvol_owner { const void *owner; uint32_t gain; int media; };
static uint32_t media_gain = 65536;
static struct osvol_owner osvol_owners[AX_GROUP_OWNERS];
static uint32_t osvol_of(const void *owner)
{
    if (owner) for (int i = 0; i < AX_GROUP_OWNERS; i++) if (osvol_owners[i].owner == owner)
        return osvol_owners[i].media ? media_gain : osvol_owners[i].gain;
    return 65536;
}
static void set_gains(struct voice *p)
{
    int pan = p->pan < -32768 ? -32768 : p->pan > 32767 ? 32767 : p->pan;
    int vol = p->vol < 0 ? 0 : p->vol > 65536 ? 65536 : p->vol;
    const void *who = p->owner ? p->owner : p->fown;
    if (who) vol = (int)((int64_t)vol * osvol_of(who) >> 16);
    struct group_values *g = owner_groups(p->owner, 0);
    if (g) {
        unsigned k = (p->vflags >> 8) & 3;
        vol = (int)((int64_t)vol * g->volume[k] * g->duck[k] >> 32);
        if (g->paused[k]) {
            vol = 0;
            if (p->after != AXA_GROUP_PAUSE) p->vflags |= AX_GROUP_HELD;
        }
    }
    int64_t l = pan > 0 ? 32768 - pan : 32768, r = pan < 0 ? 32768 + pan : 32768;
    if (pan == 32767) l = 0;                                  // full right: the left is silent
    p->gl = (int)(vol * l / 32768);
    p->gr = (int)(vol * r / 32768);
}
// Ramp to the targets over `frames` output frames (at least RAMP_MIN).
static void ramp_to(struct voice *p, uint32_t frames)
{
    if (frames < RAMP_MIN) frames = RAMP_MIN;
    int d = p->gl - p->cl, e = p->gr - p->cr;
    if (d < 0) d = -d;
    if (e < 0) e = -e;
    if (e > d) d = e;
    p->gstep = (int)(d / frames) + 1;
}
static void group_ramp_to(struct voice *p, uint32_t frames)
{
    p->group_l0 = p->cl; p->group_r0 = p->cr;
    p->group_at = 0; p->group_total = frames < RAMP_MIN ? RAMP_MIN : frames;
    p->gstep = -1; // exact duration, including long ramps below one gain unit per frame
}
// Kernel voices (vol 0..256, pan -128..127): at once, no ramp.
static void set_gains_now(struct voice *p, int vol256, int pan128)
{
    p->vol = vol256 * 256; p->pan = pan128 * 256;
    set_gains(p);
    p->cl = p->gl; p->cr = p->gr;
    p->gstep = 1;
}

static int alloc_voice(int lo, int hi)
{
    for (int i = lo; i < hi; i++) if (v[i].type == V_FREE) return i;
    return -1;
}
static int bytes_per_sample(uint32_t fmt) { return fmt == AX_F32 ? 4 : fmt == AX_U8 ? 1 : 2; }

static uint32_t step_for(uint32_t rate)
{
    return (uint32_t)(((uint64_t)rate << 16) / AUDIO_RATE);
}

// ---------------------------------------------------------------- mixing --
#define MIX_CHUNK 256

// One sample of channel c (0 / 1) of the frame at f, as s16.
static inline int32_t smp(const struct voice *p, const uint8_t *f, int c)
{
    if (p->fmt == AX_S16) return ((const int16_t *)f)[c];
    if (p->fmt == AX_U8) return ((int32_t)f[c] - 128) << 8;
    float x = ((const float *)f)[c] * 32767.0f;
    return x >= 32767.0f ? 32767 : x <= -32768.0f ? -32768 : (int32_t)x;
}

// A handle stream keeps its last 2 ms (source frames) back from the mix
// until it is known whether more comes: then they are mixed normally, or
// as a fade-out when it ends or runs out (a stop never clicks).
static uint32_t reserve_of(const struct voice *p)
{
    if (!p->owner || p->type != V_STREAM || p->paced || p->fading) return 0;
    return (uint32_t)(((uint64_t)FADE_OUT * p->step) >> 16) + 2;
}

static int use_hq(const struct voice *p)
{
    return p->rate != AUDIO_RATE || (p->vflags & PIN_VOICE_HQ);
}

static int32_t hq_sample(const struct voice *p, int relative, unsigned channel)
{
    if (p->type == V_SAMPLE && relative < 0) {
        int64_t at = (int64_t)p->pos + relative;
        uint32_t end = p->loop && p->loop_end ? p->loop_end : p->nframes;
        if (p->loop && end > p->loop_start && p->played >= end && at < p->loop_start) {
            uint64_t back = (uint64_t)((int64_t)p->loop_start - at);
            at = end - 1 - (back - 1) % (end - p->loop_start);
        }
        if (at < 0) at = 0;
        return smp(p, p->src + (size_t)at * p->bpf, p->channels > 1 ? channel : 0);
    }
    if (relative < 0) {
        if ((uint32_t)-relative <= p->hq_have)
            return p->hq_history[(p->hq_at + 16 + relative) & 15][channel];
        // Beginning of a voice: extend its first sample without reading
        // memory before the caller's buffer.
        relative = 0;
    }
    uint32_t at;
    if (p->type == V_STREAM) {
        uint32_t avail = p->tail - p->head;
        if ((uint32_t)relative >= avail) relative = avail ? (int)avail - 1 : 0;
        at = (p->head + (uint32_t)relative) % p->nframes;
    } else {
        uint32_t end = p->loop && p->loop_end ? p->loop_end : p->nframes;
        at = p->pos + (uint32_t)relative;
        if (at >= end) at = p->loop && end > p->loop_start ? p->loop_start + (at - end) % (end - p->loop_start) : end - 1;
    }
    return smp(p, p->src + (size_t)at * p->bpf, p->channels > 1 ? channel : 0);
}

static void hq_advance(struct voice *p, uint32_t count)
{
    if (p->type != V_STREAM || !use_hq(p)) return;
    if (p->type == V_STREAM && count > p->tail - p->head) count = p->tail - p->head;
    for (uint32_t i = 0; i < count; i++) {
        p->hq_history[p->hq_at][0] = (int16_t)hq_sample(p, (int)i, 0);
        p->hq_history[p->hq_at][1] = (int16_t)hq_sample(p, (int)i, 1);
        p->hq_at = (p->hq_at + 1) & 15;
        if (p->hq_have < 16) p->hq_have++;
    }
}

static void hq_resample(const struct voice *p, int32_t *left, int32_t *right)
{
    unsigned table = 0;
    // Choose a conservative anti-alias cutoff for downsampling, including
    // pitch. Tables cover all permitted rates/pitches, without IRQ-time libm.
    static const uint32_t limit[] = {65536, 49152, 32768, 16384, 8192, 4096};
    uint32_t cutoff = p->step > 65536 ? (uint32_t)((1ULL << 32) / p->step) : 65536;
    while (table < 5 && limit[table] > cutoff) table++;
    unsigned phase = (p->frac + 32) >> 6;
    const int16_t *coef = hq_coeff[table][phase];
    uint32_t end = p->loop && p->loop_end ? p->loop_end : p->nframes;
    if (p->type == V_SAMPLE && p->fmt == AX_S16 && p->channels == 1 && p->pos >= 15 && p->pos + 16 < end &&
        (!p->loop || p->played < end || p->pos >= p->loop_start + 15)) {
        const int16_t *mono = (const int16_t *)p->src + p->pos - 15;
        int64_t sum = 0;
#if defined(__aarch64__) && !defined(HOST)
        int64x2_t accum = vdupq_n_s64(0);
        for (int j = 0; j < HQ_TAPS; j += 8) {
            int16x8_t a = vld1q_s16(mono + j), c = vld1q_s16(coef + j);
            accum = vpadalq_s32(vpadalq_s32(accum, vmull_s16(vget_low_s16(a), vget_low_s16(c))), vmull_s16(vget_high_s16(a), vget_high_s16(c)));
        }
        sum = vaddvq_s64(accum);
#elif defined(__SSE2__)
        __m128i accum = _mm_setzero_si128();
        for (int j = 0; j < HQ_TAPS; j += 8) {
            __m128i product = _mm_madd_epi16(_mm_loadu_si128((const __m128i *)(mono + j)), _mm_loadu_si128((const __m128i *)(coef + j)));
            __m128i sign = _mm_srai_epi32(product, 31);
            accum = _mm_add_epi64(accum, _mm_add_epi64(_mm_unpacklo_epi32(product, sign), _mm_unpackhi_epi32(product, sign)));
        }
        sum = _mm_cvtsi128_si64(accum) + _mm_cvtsi128_si64(_mm_srli_si128(accum, 8));
#else
        for (int j = 0; j < HQ_TAPS; j++) sum += (int32_t)mono[j] * coef[j];
#endif
        *left = *right = (int32_t)(sum / 32767);
        return;
    }
    int16_t window[HQ_TAPS * 2];
    const int16_t *src = 0;
    if (p->type == V_SAMPLE && p->fmt == AX_S16 && p->channels == 2 && p->pos >= 15 && p->pos + 16 < end &&
        (!p->loop || p->played < end || p->pos >= p->loop_start + 15))
        src = (const int16_t *)p->src + (size_t)(p->pos - 15) * 2;
    else if (p->type == V_STREAM && p->fmt == AX_S16 && p->hq_have >= 15 && p->tail - p->head >= 17) {
        for (unsigned j = 0; j < 15; j++) {
            unsigned at = (p->hq_at + j + 1) & 15;
            window[j * 2] = p->hq_history[at][0]; window[j * 2 + 1] = p->hq_history[at][1];
        }
        uint32_t at = p->head % p->nframes;
        const int16_t *ring = (const int16_t *)p->src;
        for (unsigned j = 15; j < HQ_TAPS; j++) {
            window[j * 2] = ring[at * p->channels];
            window[j * 2 + 1] = p->channels == 2 ? ring[at * 2 + 1] : window[j * 2];
            if (++at == p->nframes) at = 0;
        }
        src = window;
    }
    if (src) {
        int64_t sum_l = 0, sum_r = 0;
#if defined(__aarch64__) && !defined(HOST)
        int64x2_t al = vdupq_n_s64(0), ar = vdupq_n_s64(0);
        for (int j = 0; j < HQ_TAPS; j += 8) {
            int16x8x2_t slr = vld2q_s16(src + j * 2);
            int16x8_t c = vld1q_s16(coef + j);
            al = vpadalq_s32(vpadalq_s32(al, vmull_s16(vget_low_s16(slr.val[0]), vget_low_s16(c))), vmull_s16(vget_high_s16(slr.val[0]), vget_high_s16(c)));
            ar = vpadalq_s32(vpadalq_s32(ar, vmull_s16(vget_low_s16(slr.val[1]), vget_low_s16(c))), vmull_s16(vget_high_s16(slr.val[1]), vget_high_s16(c)));
        }
        sum_l = vaddvq_s64(al); sum_r = vaddvq_s64(ar);
#elif defined(__SSE2__)
        __m128i al = _mm_setzero_si128(), ar = _mm_setzero_si128(), z = _mm_setzero_si128();
        for (int j = 0; j < HQ_TAPS; j += 8) {
            __m128i c = _mm_loadu_si128((const __m128i *)(coef + j));
            __m128i s0 = _mm_loadu_si128((const __m128i *)(src + j * 2));
            __m128i s1 = _mm_loadu_si128((const __m128i *)(src + j * 2 + 8));
            __m128i pl = _mm_add_epi32(_mm_madd_epi16(s0, _mm_unpacklo_epi16(c, z)), _mm_madd_epi16(s1, _mm_unpackhi_epi16(c, z)));
            __m128i pr = _mm_add_epi32(_mm_madd_epi16(s0, _mm_unpacklo_epi16(z, c)), _mm_madd_epi16(s1, _mm_unpackhi_epi16(z, c)));
            __m128i sign_l = _mm_srai_epi32(pl, 31), sign_r = _mm_srai_epi32(pr, 31);
            al = _mm_add_epi64(al, _mm_add_epi64(_mm_unpacklo_epi32(pl, sign_l), _mm_unpackhi_epi32(pl, sign_l)));
            ar = _mm_add_epi64(ar, _mm_add_epi64(_mm_unpacklo_epi32(pr, sign_r), _mm_unpackhi_epi32(pr, sign_r)));
        }
        sum_l = _mm_cvtsi128_si64(al) + _mm_cvtsi128_si64(_mm_srli_si128(al, 8));
        sum_r = _mm_cvtsi128_si64(ar) + _mm_cvtsi128_si64(_mm_srli_si128(ar, 8));
#else
        for (int j = 0; j < HQ_TAPS; j++) { sum_l += (int32_t)src[j * 2] * coef[j]; sum_r += (int32_t)src[j * 2 + 1] * coef[j]; }
#endif
        *left = (int32_t)(sum_l / 32767); *right = (int32_t)(sum_r / 32767);
        return;
    }
    int16_t l[HQ_TAPS], r[HQ_TAPS];
    for (int j = 0; j < HQ_TAPS; j++) { l[j] = (int16_t)hq_sample(p, j - 15, 0); r[j] = (int16_t)hq_sample(p, j - 15, 1); }
    int64_t sum_l = 0, sum_r = 0;
#if defined(__aarch64__) && !defined(HOST)
    int64x2_t accum_l = vdupq_n_s64(0), accum_r = vdupq_n_s64(0);
    for (int j = 0; j < HQ_TAPS; j += 8) {
        int16x8_t c = vld1q_s16(coef + j), sl = vld1q_s16(l + j), sr = vld1q_s16(r + j);
        int32x4_t ll = vmull_s16(vget_low_s16(sl), vget_low_s16(c));
        int32x4_t lh = vmull_s16(vget_high_s16(sl), vget_high_s16(c));
        int32x4_t rl = vmull_s16(vget_low_s16(sr), vget_low_s16(c));
        int32x4_t rh = vmull_s16(vget_high_s16(sr), vget_high_s16(c));
        accum_l = vpadalq_s32(vpadalq_s32(accum_l, ll), lh);
        accum_r = vpadalq_s32(vpadalq_s32(accum_r, rl), rh);
    }
    sum_l = vaddvq_s64(accum_l); sum_r = vaddvq_s64(accum_r);
#else
    for (int j = 0; j < HQ_TAPS; j++) { sum_l += (int32_t)l[j] * coef[j]; sum_r += (int32_t)r[j] * coef[j]; }
#endif
    *left = (int32_t)(sum_l / 32767);
    *right = (int32_t)(sum_r / 32767);
}

static void set_ev(struct voice *p, uint32_t bits) { __atomic_fetch_or(&p->evbits, bits, __ATOMIC_RELEASE); }

// A stream's fade-out is done (or a stream had nothing left at all).
static void marks_hit(struct voice *p);
static void drained(struct voice *p)
{
    p->head = p->tail;
    if (p->npm) marks_hit(p);
    p->fading = 0;
    struct audio_echo *echo = echo_of(p);
    if (echo && !echo->tailing && p->ended) {
        echo->tailing = 1; echo->remaining = AUDIO_ECHO_TAIL;
        p->state = AXS_PLAYING;
        return; // the final DRAINED follows the bounded effect tail
    }
    p->state = AXS_DRAINED;
    p->end_abs = 0;
    if (!p->ended) p->underruns++;
    set_ev(p, AXE_DRAINED | (p->ended ? 0 : AXE_EARLY));
}

// The gain ramp reached silence with a pause / stop pending.
static void ramp_done(struct voice *p)
{
    int a = p->after;
    p->after = AXA_NONE;
    if (a == AXA_PAUSE) { p->state = AXS_PAUSED; p->end_abs = 0; return; }
    if (a == AXA_GROUP_PAUSE) { p->vflags |= AX_GROUP_HELD; p->end_abs = 0; return; }
    if (p->type == V_STREAM) { p->head = p->tail; p->state = AXS_STOPPED; p->end_abs = 0; p->fading = 0; return; }
    p->state = AXS_STOPPED;
    p->type = V_FREE;                                        // a sound's voice: done (the handle reads STOPPED)
}

static void pm_push(struct voice *p, uint32_t at, uint32_t kind, uint32_t id, uint32_t rate)
{
    if (p->npm >= 8) return;
    p->pm[p->npm].at = at; p->pm[p->npm].kind = kind; p->pm[p->npm].id = id; p->pm[p->npm].rate = rate;
    p->npm++;
}
// The stream reached its next marker(s): a rate change, an event.
static void marks_hit(struct voice *p)
{
    while (p->npm && (int32_t)(p->head - p->pm[0].at) >= 0) {
        uint32_t kind = p->pm[0].kind, id = p->pm[0].id, rate = p->pm[0].rate;
        for (int k = 1; k < p->npm; k++) p->pm[k - 1] = p->pm[k];
        p->npm--;
        if (rate && rate != p->rate) {
            p->rate = rate;
            p->base_step = step_for(rate);
            p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16);
        }
        if (kind) {
            p->marks_played++;
            p->last_mark = id;
            if (p->nfired < 4) p->fired[p->nfired++] = id; else p->fired[3] = id;
            set_ev(p, AXE_MARK);
        }
    }
}

// Mixes up to n frames of one voice into acc; returns how many it produced
// (fewer than n only when a stream runs dry, or a voice ends / pauses).
static uint32_t mix_voice(struct voice *p, int32_t *acc, uint32_t n)
{
    uint32_t rs = reserve_of(p);
    struct audio_echo *echo = echo_of(p);
    if (p->flt.on) {                                                // back after a silence: where its program is now
        if (flt_now - p->flt_seen > FLT_STALE) flt_resync(p);
        p->flt_seen = flt_now;
    }
    for (uint32_t i = 0; i < n; i++) {
        int32_t l, r;
        int finish_stream = 0;
        int32_t fade_env = -1;                                      // filtered voices: the 2 ms fade goes after the filter
        if (echo && echo->tailing) {
            if (!echo->remaining) {
                if (p->type == V_STREAM) drained(p);
                else { p->type = V_FREE; p->state = AXS_STOPPED; if (p->owner && (p->vflags & PIN_VOICE_EVENTS)) set_ev(p, AXE_DRAINED); }
                return i;
            }
            l = r = 0; goto effect_frame;
        }
        if (p->type == V_TONE) {
            if (p->wait) { p->wait--; continue; }
            if (!p->left) { p->type = V_FREE; return i; }
            uint32_t idx = p->phase >> 24, f = (p->phase >> 16) & 0xff;
            int32_t a = sine[idx], b = sine[(idx + 1) & 255];
            int32_t s = a + (((b - a) * (int32_t)f) >> 8);          // -1000..1000
            // 5 ms attack / release
            uint32_t done = p->total - p->left, env = 256;
            if (done < 240) env = done * 256 / 240;
            if (p->left < 240) env = p->left * 256 / 240;
            s = s * 32 * (int32_t)env / 256;                        // ~ +-32000
            l = r = s;
            p->phase += p->dphase;
            p->left--;
        } else {
            uint32_t ch = p->channels;
            const uint8_t *a, *b;
            if (p->type == V_STREAM) {
                if (p->npm) marks_hit(p);
                uint32_t avail = p->tail - p->head;
                if (avail <= rs || !avail) {                         // starved (or only its reserve left)
                    if (i) p->partial_fills++;
                    if (p->fading) drained(p);
                    return i;
                }
                a = p->src + (size_t)(p->head % p->nframes) * p->bpf;
                b = avail > 1 ? p->src + (size_t)((p->head + 1) % p->nframes) * p->bpf : a;
            } else {
                uint32_t end = p->loop && p->loop_end ? p->loop_end : p->nframes;
                if (p->pos >= end) {
                    if (p->loop && end > p->loop_start) p->pos = p->loop_start + (p->pos - end) % (end - p->loop_start);
                    else {
                        if (echo) { echo->tailing = 1; echo->remaining = AUDIO_ECHO_TAIL; l = r = 0; goto effect_frame; }
                        p->type = V_FREE; p->state = AXS_STOPPED;
                        if (p->owner && (p->vflags & PIN_VOICE_EVENTS)) set_ev(p, AXE_DRAINED);
                        return i;
                    }
                }
                a = p->src + (size_t)p->pos * p->bpf;
                uint32_t nx = p->pos + 1 < end ? p->pos + 1 : (p->loop ? p->loop_start : p->pos);
                b = p->src + (size_t)nx * p->bpf;
            }
            if (use_hq(p)) hq_resample(p, &l, &r);
            else {
                int32_t f = (int32_t)(p->frac & 0xffff);
                int32_t a0 = smp(p, a, 0), b0 = smp(p, b, 0);
                l = a0 + (int32_t)(((int64_t)(b0 - a0) * f) >> 16);
                if (ch > 1) { int32_t a1 = smp(p, a, 1), b1 = smp(p, b, 1); r = a1 + (int32_t)(((int64_t)(b1 - a1) * f) >> 16); }
                else r = l;
            }
            p->frac += p->step;
            uint32_t adv = p->frac >> 16;
            p->frac &= 0xffff;
            p->played += adv;
            hq_advance(p, adv);
            if (p->type == V_STREAM) {
                uint32_t avail = p->tail - p->head;
                p->head += adv < avail ? adv : avail;
                if (p->fading) {                                    // the last 2 ms: linear fade to 0
                    uint32_t env = p->fade_total ? (uint32_t)((uint64_t)p->fade_left * 65536 / p->fade_total) : 0;
                    if (p->flt.on) fade_env = (int32_t)env;
                    else {
                        l = (int32_t)((int64_t)l * env >> 16);
                        r = (int32_t)((int64_t)r * env >> 16);
                    }
                    if (p->fade_left) p->fade_left--;
                    if (!p->fade_left) finish_stream = 1;
                }
            } else {
                p->pos += adv;
            }
        }
effect_frame:
        if (echo) { audio_echo_mix(echo, &l, &r); if (echo->tailing && echo->remaining) echo->remaining--; }
        if (p->flt.on) {                                            // the owner filter: muffled / shut programs only
            flt_frame(&p->flt, &l, &r);
            if (fade_env >= 0) { l = (int32_t)((int64_t)l * fade_env >> 16); r = (int32_t)((int64_t)r * fade_env >> 16); }
        }
        if (p->cl != p->gl || p->cr != p->gr) {                     // volume / pan / pause ramps
            if (p->gstep < 0) {
                if (p->group_at < p->group_total) p->group_at++;
                p->cl = p->group_l0 + (int)((int64_t)(p->gl - p->group_l0) * p->group_at / p->group_total);
                p->cr = p->group_r0 + (int)((int64_t)(p->gr - p->group_r0) * p->group_at / p->group_total);
            } else {
                int s = p->gstep;
                p->cl += p->gl - p->cl > s ? s : p->gl - p->cl < -s ? -s : p->gl - p->cl;
                p->cr += p->gr - p->cr > s ? s : p->gr - p->cr < -s ? -s : p->gr - p->cr;
            }
        }
        acc[2 * i]     += (int32_t)((int64_t)l * p->cl >> 16);
        acc[2 * i + 1] += (int32_t)((int64_t)r * p->cr >> 16);
        if (finish_stream) { drained(p); return i + 1; }
        if (p->after && !p->cl && !p->cr && !p->gl && !p->gr) { ramp_done(p); return i + 1; }
    }
    return n;
}

// The same, counted when the voice is filtered: what muffling costs
// (ax_filter_info; an open voice pays one test).
static uint32_t mix_voice_counted(struct voice *p, int32_t *acc, uint32_t n)
{
    if (!p->flt.on) return mix_voice(p, acc, n);
    uint64_t t0 = now_ticks();
    uint32_t got = mix_voice(p, acc, n);
    flt_stat.ticks += now_ticks() - t0;
    flt_stat.frames += got;
    flt_stat.calls++;
    return got;
}

// Mix n frames for ring position `at` (0 = not for the ring: host tests).
// A stream remembers where its audio ends in the ring, so a refill that
// arrives before the DMA gets there continues exactly at that frame.
static void mix_at(uint64_t at, int16_t *out, uint32_t n)
{
    while (n) {
        uint32_t k = n > MIX_CHUNK ? MIX_CHUNK : n;
        int32_t acc[MIX_CHUNK * 2], keep[MIX_CHUNK * 2];      // keep: voices the overlay mute leaves alone
        int any_keep = 0;
        for (uint32_t i = 0; i < 2 * k; i++) acc[i] = 0;
        for (int i = 0; i < AUDIO_ALLV; i++)
            if (v[i].type != V_FREE && v[i].state == AXS_PLAYING && !voice_held(&v[i])) {
                if (i >= AUDIO_VOICES && v[i].type == V_STREAM && v[i].head == v[i].tail) { v[i].type = V_FREE; continue; }   // a tail, played out
                if (at && audio_stream_ahead && v[i].type == V_STREAM) continue;   // late_mix's job
                if (v[i].type == V_STREAM && v[i].priming) continue;                // filling its jitter buffer
                int32_t *dst = acc;
                if (muted && v[i].owner && audio_owner_unmuted && audio_owner_unmuted(v[i].owner)) {
                    if (!any_keep) { for (uint32_t j = 0; j < 2 * k; j++) keep[j] = 0; any_keep = 1; }
                    dst = keep;
                }
                uint32_t got = mix_voice_counted(&v[i], dst, k);
                if (at && v[i].type == V_STREAM && got) v[i].end_abs = at + got;
                if (at && v[i].type == V_STREAM && got < k) v[i].starved = 1;
            }
        int target = muted ? 0 : master * 256;                     // 0..65536
        for (uint32_t i = 0; i < k; i++) {
            if (gain_cur != target) {                               // ~5 ms full ramp
                int d = target - gain_cur, s = 65536 / 240;
                gain_cur += d > s ? s : d < -s ? -s : d;
            }
            for (int c = 0; c < 2; c++) {
                int64_t x = (int64_t)acc[2 * i + c] * gain_cur >> 16;
                if (any_keep) x += (int64_t)keep[2 * i + c] * (master * 256) >> 16;
                out[2 * i + c] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
        }
        out += 2 * k;
        n -= k;
        if (at) at += k;
        else flt_now += k;                                         // no hardware clock: the frames mixed are the time
    }
}

void audio_mix(int16_t *out, uint32_t n) { AUDIO_LOCK; mix_at(0, out, n); }

// ------------------------------------------------------------- hardware --
#define MARGIN 64                        // frames kept clear of the DMA read-ahead
#define INJECT_MARGIN 96                 // ~2 ms: where a late-started voice may begin

// What was written to the ring (post-gain s16 stereo), by ring frame, so a
// voice started now can be mixed into the part already written ahead.
static int16_t shadow[HDA_RING_FRAMES * 2];
static void capture_played(uint64_t from, uint32_t frames)
{
    if (!capture.info.active || !capture.output) return;
    if (frames > HDA_RING_FRAMES) {
        capture.info.lost_output_frames += frames - HDA_RING_FRAMES;
        from += frames - HDA_RING_FRAMES;
        frames = HDA_RING_FRAMES;
    }
    uint32_t room = (capture.info.output_cap - capture.info.output_bytes) / 4;
    if (frames > room) frames = room;
    int16_t *dst = (int16_t *)(void *)(capture.output + capture.info.output_bytes);
    for (uint32_t i = 0; i < frames; i++) {
        uint32_t at = (uint32_t)((from + i) % HDA_RING_FRAMES);
        dst[i * 2] = shadow[at * 2];
        dst[i * 2 + 1] = shadow[at * 2 + 1];
    }
    capture.info.output_bytes += frames * 4;
    if (capture.info.output_bytes == capture.info.output_cap) capture.info.active = 0;
}
static void put_ring(uint64_t at, const int16_t *lr, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        unsigned j = (unsigned)((at + i) % HDA_RING_FRAMES);
        shadow[2 * j] = lr ? lr[2 * i] : 0;
        shadow[2 * j + 1] = lr ? lr[2 * i + 1] : 0;
    }
    hdmi_audio_put((unsigned)(at % HDA_RING_FRAMES), lr, n);
}

int audio_init(void)
{
    for (unsigned i = 1; i < 128; i++) { free(effects[i].echo); effects[i].echo = 0; effects[i].owner = 0; }
    AUDIO_LOCK;
    for (int i = 0; i < AUDIO_ALLV; i++) { v[i].type = V_FREE; v[i].owner = 0; }
    for (int i = 0; i < AX_SOUNDS; i++) snd[i].owner = 0;
    media_gain = 65536;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) flt_owners[i].owner = osvol_owners[i].owner = 0;
    gain_cur = master * 256;
    // The hardware reset is silent; keep late mixing/capture shadow in sync.
    memset(shadow,0,sizeof shadow);
    if (audio_monitor_gap) audio_monitor_gap();
    hw = hdmi_audio_init() == 0;
    pumps = 0;
    abs_pos = 0; last_pos = hdmi_audio_pos(); wr_abs = MARGIN;
    last_t = init_t = sum_t = now_ticks();
    sum_pos = 0; gap_max = 0;
    return hw ? 0 : -1;
}

int audio_hw_ok(void) { return hw; }

static void summary(void)
{
    char m[72];
    const char *s = hdmi_audio_status();
    int n = 0;
    for (const char *t = "audio: "; *t; t++) m[n++] = *t;
    for (; *s && n < 70; s++) m[n++] = *s;
    m[n] = 0;
    dbg_log(m);
    dbg_logdec("audio: underruns ", underruns);
    dbg_logdec("audio: dma frames played ", (long)abs_pos);
    {   // One steady-state line per summary: DMA rate over the interval (should
        // be 48000), the longest pump gap (must stay well under the 48 ms lead),
        // and the glitch counters.
        uint64_t now = now_ticks(), dt = now - sum_t;
        uint32_t vals[8] = {
            dt ? (uint32_t)((abs_pos - sum_pos) * tick_hz() / dt) : 0,
            (uint32_t)(gap_max * 1000000 / tick_hz()),
            underruns, stream_gaps, stream_joins, pos_glitches, irq_refills, audio_lead };
        // (two lines: the debug log holds 72 characters per line)
        static const char *const lab[8] = { "audio: steady Hz ", " gapmax us ", " irq ", " lead ",
                                            "audio: steady urun ", " sgap ", " join ", " posglitch " };
        { uint32_t t[8] = { vals[0], vals[1], vals[6], vals[7], vals[2], vals[3], vals[4], vals[5] };
          for (int k = 0; k < 8; k++) vals[k] = t[k]; }
        char ln[80];
        n = 0;
        for (int k = 0; k < 8; k++) {
            for (const char *t = lab[k]; *t && n < 60; t++) ln[n++] = *t;
            char d[12]; int j = 0; uint32_t x = vals[k];
            do { d[j++] = (char)('0' + x % 10); x /= 10; } while (x && j < 11);
            while (j && n < 71) ln[n++] = d[--j];
            if (k == 3 || k == 7) { ln[n] = 0; dbg_log(ln); n = 0; }
        }
        if (irq_refills) {                     // the refill's CPU cost: share of core 0, longest one
            char l3[72];
            uint32_t pm = (uint32_t)(irq_ticks * 10000 / (dt ? dt : 1));       // 0.01 %
            uint32_t mx = (uint32_t)(irq_ticks_max * 1000000 / tick_hz());
            uint32_t av = (uint32_t)(irq_ticks * 1000000 / tick_hz() / irq_refills);
            const char *lb[3] = { "audio: steady irq cpu 0.01% ", " avg us ", " max us " };
            uint32_t vv[3] = { pm, av, mx };
            n = 0;
            for (int k = 0; k < 3; k++) {
                for (const char *t = lb[k]; *t && n < 60; t++) l3[n++] = *t;
                char d[12]; int j = 0; uint32_t x = vv[k];
                do { d[j++] = (char)('0' + x % 10); x /= 10; } while (x && j < 11);
                while (j && n < 71) l3[n++] = d[--j];
            }
            l3[n] = 0;
            dbg_log(l3);
        }
        sum_t = now; sum_pos = abs_pos; gap_max = 0; irq_refills = 0; irq_ticks = irq_ticks_max = 0;
    }
    for (int i = 0; i < AUDIO_VOICES; i++) {          // per app: gaps, buffered ms (avg / lowest), speed
        struct voice *p = &v[i];
        if (p->type != V_STREAM || !p->paced || (!p->s_lvl_n && !p->s_gaps)) continue;
        char l4[72];
        const char *lb[4] = { " gaps ", " buf ms ", "/", " ppm " };
        uint32_t avg = p->s_lvl_n ? (uint32_t)(p->s_lvl_sum / p->s_lvl_n) : 0;
        int32_t ppm = (int32_t)(((int64_t)p->step - p->base_step) * 1000000 / (p->base_step ? p->base_step : 1));
        uint32_t vv[4] = { p->s_gaps, avg / 48, p->s_lvl_min / 48, (uint32_t)(ppm < 0 ? -ppm : ppm) };
        n = 0;
        for (const char *t = "audio: "; *t; t++) l4[n++] = *t;
        for (const char *t = p->name; *t && n < 32; t++) l4[n++] = *t;
        for (int k = 0; k < 4; k++) {
            for (const char *t = lb[k]; *t && n < 66; t++) l4[n++] = *t;
            if (k == 3 && ppm < 0 && n < 70) l4[n++] = '-';
            char d[12]; int j = 0; uint32_t x = vv[k];
            do { d[j++] = (char)('0' + x % 10); x /= 10; } while (x && j < 11);
            while (j && n < 71) l4[n++] = d[--j];
        }
        l4[n] = 0;
        dbg_log(l4);
        snprintf(l4, sizeof l4, "audio[%d]: frames %llu/%llu short %u", i,
                 (unsigned long long)p->accepted_frames, (unsigned long long)p->offered_frames, p->short_writes);
        dbg_log(l4);
        snprintf(l4, sizeof l4, "audio[%d]: partial %u joins %u late gaps %u", i,
                 p->partial_fills, p->joins, p->late_gaps);
        dbg_log(l4);
        p->s_gaps = 0; p->s_lvl_n = 0; p->s_lvl_sum = 0; p->s_lvl_min = 0;
    }
#ifndef HOST
    if (summary_done <= 1) {   // pixel clock cross-check for CTS, first summary only: the two
        // firmware mailbox calls take ~30 ms, and every 20 s that was a 35 ms
        // stall in the frame (pump bucket "st", found by agent E)
        extern uint32_t hda_timing[4];
        dbg_loghex("audio: horza ", hda_timing[0]);
        dbg_loghex("audio: horzb ", hda_timing[1]);
        dbg_loghex("audio: verta ", hda_timing[2]);
        dbg_loghex("audio: vertb ", hda_timing[3]);
        dbg_logdec("audio: fw pixel Hz ", (long)mbox_get_clock(9));
        dbg_logdec("audio: fw pixel_bvb Hz ", (long)mbox_get_clock(14));
    }
#endif
}

static void late_mix(int i);

// ---- paced streams: jitter buffer + drift ----------------------------------
#define PACE_MAX_PPM 3000                // speed correction limit (0.3 %)
static uint32_t pace_prime(const struct voice *p)
{
    // two writes (one missed vsync is ridden out) + `extra`: 6 ms to start,
    // 4 ms more after each gap, slowly given back; 24..80 ms, and below the
    // app's queue limit
    if (p->prime_fixed) return p->prime_fixed;
    uint32_t w = p->avg_write >> 4, t = 2 * w + p->extra;
    if (t < 1152) t = 1152;
    if (t > 3840) t = 3840;
    if (p->cap && t > p->cap * 3 / 4) t = p->cap * 3 / 4;
    return t;
}
// frames buffered for a stream, at the output rate: its queue + what is
// already mixed into the ring ahead of the DMA
static uint32_t pace_level(const struct voice *p)
{
    uint64_t q = (uint64_t)(p->tail - p->head) * 65536 / (p->base_step ? p->base_step : 65536);
    if (!p->priming && p->end_abs > abs_pos) q += p->end_abs - abs_pos;
    return (uint32_t)(q > 0x7fffffff ? 0x7fffffff : q);
}
static void pace_start(struct voice *p)
{
    p->priming = 0;
    p->starved = 0;
    p->end_abs = 0;                               // starts ~2 ms after the DMA
    p->prime_since = 0;
    p->lvl_avg = (int32_t)(pace_level(p) << 4);
}
static void pace(struct voice *p)
{
    if (p->priming) {
        // an app that keeps less queued than the threshold (it tops up to its
        // own target) must still start: the threshold's time + 20 ms after
        // its first data (a pusher reaches the threshold well before that)
        if (p->tail != p->head && p->prime_since && abs_pos >= p->prime_since + p->prime + 960) {
            p->topup = 1;
            pace_start(p);
        }
        return;
    }
    // a real gap: the DMA got to the end of its audio with nothing new.
    // Play silence and fill the jitter buffer again instead of joining at
    // once (which leaves ~2 ms of cushion and gaps again at the next jitter).
    if (p->starved && p->tail == p->head && p->end_abs && p->end_abs < abs_pos + INJECT_MARGIN) {
        p->priming = 1;
        if (p->extra < 1920) p->extra += 192;
        p->calm = 0;
        p->prime = pace_prime(p);
        p->prime_since = 0;
        p->end_abs = 0;
        p->starved = 0;
        p->s_gaps++;
        stream_gaps++;
        return;
    }
    if (++p->calm >= 2500 && p->extra > 288) { p->calm = 0; p->extra -= 48; p->prime = pace_prime(p); }   // ~10 s calm: 1 ms back
    uint32_t lvl = pace_level(p);
    if (!p->s_lvl_n || lvl < p->s_lvl_min) p->s_lvl_min = lvl;
    p->s_lvl_sum += lvl;
    p->s_lvl_n++;
    p->lvl_avg += ((int32_t)(lvl << 4) - p->lvl_avg) / 256;
    if (p->topup || (p->owner && !(p->vflags & PIN_STREAM_FOLLOW))) { p->step = p->base_step; return; }
    // the level saws by one write around prime - write/2. Inside prime -+
    // one write: normal speed (an app pacing itself is left alone); past
    // either edge the speed follows the distance, full 0.3 % one write out.
    int32_t w = (int32_t)(p->avg_write >> 4), avg = p->lvl_avg >> 4, ppm = 0;
    if (w < 256) w = 256;
    int32_t lo = (int32_t)p->prime - w, hi = (int32_t)p->prime + w;
    if (avg < lo) ppm = (avg - lo) * PACE_MAX_PPM / w;
    else if (avg > hi) ppm = (avg - hi) * PACE_MAX_PPM / w;
    if (ppm > PACE_MAX_PPM) ppm = PACE_MAX_PPM;
    if (ppm < -PACE_MAX_PPM) ppm = -PACE_MAX_PPM;
    p->step = (uint32_t)((int64_t)p->base_step + (int64_t)p->base_step * ppm / 1000000);
}
static void pace_written(struct voice *p, uint32_t n)
{
    if (!p->avg_write) p->avg_write = n << 4;
    else p->avg_write += ((int32_t)(n << 4) - (int32_t)p->avg_write) / 8;
    if (p->priming) {
        p->prime = pace_prime(p);
        uint64_t q = (uint64_t)(p->tail - p->head) * 65536 / (p->base_step ? p->base_step : 65536);
        if (!p->prime_since) p->prime_since = abs_pos ? abs_pos : 1;
        if (q >= p->prime) { p->topup = 0; pace_start(p); }
    }
}

// ---- handle streams: start, low water, run-out -----------------------------
// Frames buffered at the output rate: the queue + what is mixed ahead.
static uint32_t out_level(const struct voice *p)
{
    uint32_t st = p->base_step ? p->base_step : p->step;
    uint64_t q = (uint64_t)(p->tail - p->head) * 65536 / (st ? st : 65536);
    if (p->state == AXS_PLAYING && !p->priming && p->end_abs > abs_pos) q += p->end_abs - abs_pos;
    return (uint32_t)(q > 0x7fffffff ? 0x7fffffff : q);
}
// For NEED: an encoded stream also counts its compressed bytes, at the
// bytes per output frame seen so far.
static uint32_t need_level(const struct voice *p)
{
    uint32_t l = out_level(p);
    const struct aenc *a = p->enc;
    if (!a) return l;
    uint64_t cq = a->ctail - a->chead, x = 0;
    if (a->used_bytes >= 4096 && a->out_frames) x = cq * a->out_frames / a->used_bytes;
    else if (cq >= a->csize / 2) x = p->low;
    return x > 0x7fffffffu - l ? 0x7fffffffu : l + (uint32_t)x;
}

// ---- encoded streams: decoding on core 0 ------------------------------------
// Under AUDIO_LOCK, on a stack of its own (the decoders want ~20 KB; the
// interrupted stack may be a game's), at most ~0.5 ms a pump.
void audio_call_on_stack(void (*fn)(void), void *top);
#ifndef HOST
static uint8_t __attribute__((aligned(16))) enc_stack[96 * 1024];
#endif
static struct { struct enc *e; struct enc_src *s; const int16_t *out; uint32_t rate; int r; } ed;
static void enc_call(void) { ed.r = enc_decode(ed.e, ed.s, &ed.out, &ed.rate); }

static void drained(struct voice *p);
// One decode step for p; -> 1 = progress (call again), 0 = nothing now.
static int enc_step(struct voice *p)
{
    struct aenc *a = p->enc;
    while (a->ncm && a->cm[0].kind != PIN_MARK_TRACK && a->chead >= a->cm[0].at) {   // events: at the PCM decoded so far
        pm_push(p, p->tail, a->cm[0].kind, a->cm[0].id, 0);
        for (int k = 1; k < a->ncm; k++) a->cm[k - 1] = a->cm[k];
        a->ncm--;
    }
    uint64_t limit = a->ctail;
    int final = a->cend;
    if (a->ncm && a->cm[0].kind == PIN_MARK_TRACK) { limit = a->cm[0].at; final = 1; }
    struct enc_src s = { a->cring, a->csize, a->chead, limit, final };
    ed.e = a->dec; ed.s = &s; ed.out = 0; ed.rate = 0;
#ifdef HOST
    enc_call();
#else
    audio_call_on_stack(enc_call, enc_stack + sizeof enc_stack);
#endif
    int r = ed.r;
    if (s.head > limit || s.head < a->chead) s.head = limit;
    a->used_bytes += s.head - a->chead;
    a->chead = s.head;
    if (r > 0) {
        uint32_t rate = ed.rate;
        if (rate < 4000 || rate > 192000) return 1;
        if (!p->rate) {
            p->rate = rate;
            p->base_step = step_for(rate);
            p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16);
        } else if (rate != a->rate) pm_push(p, p->tail, 0, 0, rate);   // the next track's rate, from its first frame
        a->rate = rate;
        uint32_t n = (uint32_t)r, at = p->tail % ENC_PCM_FRAMES;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t j = (at + i) % ENC_PCM_FRAMES;
            a->pcm[2 * j] = ed.out[2 * i];
            a->pcm[2 * j + 1] = ed.out[2 * i + 1];
        }
        __atomic_store_n(&p->tail, p->tail + n, __ATOMIC_RELEASE);
        a->out_frames += (uint64_t)n * AUDIO_RATE / rate;
        return 1;
    }
    if (r == ENC_AGAIN) return 1;
    if (r == ENC_DONE) {
        if (a->ncm && a->cm[0].kind == PIN_MARK_TRACK && a->chead == a->cm[0].at) {   // gapless: the next track
            pm_push(p, p->tail, PIN_MARK_TRACK, a->cm[0].id, 0);
            for (int k = 1; k < a->ncm; k++) a->cm[k - 1] = a->cm[k];
            a->ncm--;
            enc_track(a->dec);
            return 1;
        }
        if (a->cend && a->chead == a->ctail && !p->ended) {
            p->ended = 1;
            if (p->tail == p->head && (p->state == AXS_STARTING || (p->state == AXS_PLAYING && p->end_abs <= abs_pos))) drained(p);
        }
    }
    return 0;
}

static void enc_service(void)
{
#if !defined(HOST) && defined(USE_SMP) && USE_SMP >= 2
    if (smp_core_id() != 0) return;                // the decoders run on core 0
#endif
    uint64_t t0 = now_ticks(), lim = tick_hz() / 2000;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->type != V_STREAM || !p->enc || voice_held(p)) continue;
        for (int k = 0; k < 64; k++) {
            uint32_t q = p->tail - p->head, target = p->rate ? p->rate : AUDIO_RATE;   // ~1 s decoded ahead
            if (q + ENC_MAX_FRAMES > ENC_PCM_FRAMES || q >= target) break;
            if (!enc_step(p)) break;
            if (lim && now_ticks() - t0 > lim) return;
        }
    }
}

static void enc_drop(struct voice *p)
{
    if (!p->enc) return;
    enc_free(p->enc->dec);
    free(p->enc);
    p->enc = 0;
}

// Once per pump (each DMA period), for a program's stream.
static void tick(struct voice *p)
{
    if (voice_held(p)) return;
    struct audio_echo *echo = echo_of(p);
    if (echo && echo->tailing) return;
    if (p->state == AXS_STARTING) {
        uint32_t q = out_level(p);
        if (q >= p->start || (p->ended && p->tail != p->head)) {
            p->state = AXS_PLAYING;
            p->end_abs = 0; p->starved = 0;
            if (p->paced) pace_start(p);
        }
    }
    if (p->state != AXS_PLAYING && p->state != AXS_STARTING) return;
    uint32_t lvl = need_level(p);
    if (p->low) {
        if (lvl < p->low && p->need_armed && !p->ended && !(p->enc && p->enc->cend)) { p->need_armed = 0; set_ev(p, AXE_NEED); }
        else if (lvl >= p->low) p->need_armed = 1;
    }
    if (p->state != AXS_PLAYING || p->paced || p->fading) return;
    // Out of data (beyond the 2 ms kept back): fade those out now if it has
    // ended, or if the DMA reaches its audio before the next pump could
    // bring more.
    uint32_t rs = reserve_of(p);
    if (p->tail - p->head > rs) return;
    int near = !p->end_abs || p->end_abs < abs_pos + HDA_SEG_FRAMES + INJECT_MARGIN + MARGIN;
    if (!p->ended && !near) return;
    if (p->tail == p->head) { drained(p); return; }
    p->fading = 1;
    p->fade_total = p->fade_left = out_level(p) < FADE_OUT ? (out_level(p) ? out_level(p) : 1) : FADE_OUT;
    if (!p->end_abs || p->end_abs < abs_pos + INJECT_MARGIN) p->starved = 1;   // late_mix: at DMA + 2 ms
}

static int summary_due;
static void pump(int from_irq)
{
    uint64_t now = now_ticks();
    if (!hw) {
        if (from_irq) return;
        if (now - init_t > tick_hz() * (8 + (uint64_t)summary_done * 20)) { summary_done++; summary_due = 1; }
        return;
    }
    pumps++;
    unsigned pos = hdmi_audio_pos();
    unsigned d = (pos + HDA_RING_FRAMES - last_pos) % HDA_RING_FRAMES;
    unsigned monitor_frames = d;
    uint64_t gap = now - last_t;
    if (gap > gap_max) gap_max = gap;
    // Longer than a ring since the last pump: the DMA may have lapped us.
    if (gap > tick_hz() * (HDA_RING_FRAMES - 2 * HDA_SEG_FRAMES) / AUDIO_RATE) {
        if (capture.info.active) {
            uint64_t expected = gap * AUDIO_RATE / tick_hz();
            if (expected > d) capture.info.lost_output_frames += (uint32_t)(expected - d);
        }
        monitor_frames = 0;
        if (audio_monitor_gap) audio_monitor_gap();
        wr_abs = 0;                                    // forces a resync below
    }
#ifndef HOST
    else if (d > gap * AUDIO_RATE / tick_hz() + 2 * HDA_SEG_FRAMES) {
        // Further than the DMA can have gone in this time: a torn position
        // read. Believing it would throw away the written-ahead audio.
        pos_glitches++;
        pos = last_pos; d = 0;
        monitor_frames = 0;
        if (audio_monitor_gap) audio_monitor_gap();
    }
#endif
    if (audio_monitor_push && monitor_frames) audio_monitor_push(shadow,HDA_RING_FRAMES,abs_pos,monitor_frames);
    if (audio_viz_push && monitor_frames) audio_viz_push(shadow,HDA_RING_FRAMES,abs_pos,monitor_frames,master);
    capture_played(abs_pos, d);
    abs_pos += d;
    flt_now += d;
    last_pos = pos;
    last_t = now;
    if (wr_abs < abs_pos + MARGIN) {
        if (wr_abs) underruns++;
        wr_abs = abs_pos + MARGIN;
    }
    if (irq_mode && !from_irq) {
        // The frame loop is the backstop: if the timer refill stopped (IRQs
        // left masked somewhere), go back to the long lead until it returns.
        int late = now - last_irq_t > tick_hz() / 50;            // > 20 ms without a refill
        if (late && audio_lead != AUDIO_LEAD_FRAMES) irq_stalls++;
        audio_lead = late ? AUDIO_LEAD_FRAMES : AUDIO_LEAD_IRQ_FRAMES;
        audio_stream_ahead = late ? 0 : AUDIO_STREAM_AHEAD_FRAMES;
    }
    enc_service();
    // Streams: new audio goes in right after their old audio (or ~2 ms
    // after the DMA after a real gap), inside the part already written
    // ahead; with audio_stream_ahead, only that far ahead of the DMA.
    for (int i = 0; i < AUDIO_VOICES; i++)
        if (v[i].type == V_STREAM) {
            if (v[i].paced && v[i].state == AXS_PLAYING && !voice_held(&v[i])) pace(&v[i]);
            if (v[i].owner) tick(&v[i]);
        }
    for (int i = 0; i < AUDIO_ALLV; i++)
        if (v[i].type == V_STREAM && v[i].state == AXS_PLAYING && !voice_held(&v[i]) && (v[i].tail != v[i].head || echo_tail(&v[i]))) late_mix(i);
    uint64_t target = abs_pos + audio_lead;
    while (wr_abs < target) {
        int16_t tmp[MIX_CHUNK * 2];
        uint32_t k = (uint32_t)(target - wr_abs);
        if (k > MIX_CHUNK) k = MIX_CHUNK;
        mix_at(wr_abs, tmp, k);
        put_ring(wr_abs, tmp, k);
        wr_abs += k;
    }
#ifndef AUDIO_SUMMARY_S
#define AUDIO_SUMMARY_S 20                 // status lines on the debug log every N s (0 = once)
#endif
    if (!from_irq && now - init_t > tick_hz() * (8 + (uint64_t)summary_done * AUDIO_SUMMARY_S) && (AUDIO_SUMMARY_S || !summary_done)) {
        summary_done++;
        summary_due = 1;                   // logged by audio_pump() after the lock: the
                                           // mailbox + debug log took ~30 ms with IRQs masked
    }
}

void audio_pump(void)
{
#ifndef HOST
    if (chore_fg_skip(CH_AUDIO)) return;       // agent F hook (SMP stage 2): core 0's chore loop pumps it
#endif
    {
        AUDIO_LOCK;
        pump(0);
    }
    if (summary_due) { summary_due = 0; summary(); }
}

#ifndef HOST
// ---- timer refill -------------------------------------------------------------
// The EL1 virtual timer (CNTV, PPI 27; bgsched owns the GIC and CNTHP = PPI
// 26, the app watcher gets CNTP = PPI 30) fires
// every AUDIO_IRQ_US and tops the ring up, so the frame loop's stalls (Wi-Fi,
// system-drive writes, loading a game) no longer starve the audio.
// bgsched_init enables the PPI and calls audio_timer_start once its own
// interrupt self-test passed; bg_irq_c hands PPI 27 to audio_timer_irq.
// The refill runs on its own stack: the interrupted one may be a game's.
#define AUDIO_IRQ_US 2000
static uint8_t __attribute__((aligned(16))) irq_stack[16384];
void audio_call_on_stack(void (*fn)(void), void *top);
__asm__(".text\n.balign 4\n.global audio_call_on_stack\n"
        "audio_call_on_stack:\n"
        "    mov  x9, sp\n"
        "    mov  sp, x1\n"
        "    stp  x9, x30, [sp, #-16]!\n"
        "    blr  x0\n"
        "    ldp  x9, x30, [sp], #16\n"
        "    mov  sp, x9\n"
        "    ret\n");
static void timer_rearm(void)
{
    uint64_t t = (uint64_t)AUDIO_IRQ_US * read_cntfrq() / 1000000;
    __asm__ volatile("msr cntv_tval_el0, %0; msr cntv_ctl_el0, %1; isb" :: "r"(t), "r"(1ULL) : "memory");
}
static void irq_pump(void)
{
    AUDIO_LOCK;                                // agent F hook (SMP stage 2): core 1 may be inside an audio call
    irq_refills++;
    uint64_t t0 = last_irq_t = now_ticks();
    pump(1);
    uint64_t d = now_ticks() - t0;
    irq_ticks += d;
    if (d > irq_ticks_max) irq_ticks_max = d;
}
void audio_timer_irq(void)                     // IRQs masked (exception entry)
{
    timer_rearm();                             // clears the timer's level before the EOI
    if (hw) audio_call_on_stack(irq_pump, irq_stack + sizeof irq_stack);
}
static volatile uint32_t dma_irqs;
void audio_dma_irq(void)                       // IRQs masked (exception entry)
{
    if (!hdmi_audio_dma_irq_ack()) return;     // ack before the EOI (level interrupt)
    dma_irqs++;
    if (hw) audio_call_on_stack(irq_pump, irq_stack + sizeof irq_stack);
}
uint32_t audio_dma_irq_count(void) { return dma_irqs; }
int audio_dma_irq_start(void)
{
    if (!hw || hdmi_audio_dma_irq_id() < 0) return -1;
    {
        AUDIO_LOCK;
        last_irq_t = now_ticks();
        irq_mode = 1;
        audio_lead = AUDIO_LEAD_IRQ_FRAMES;    // step 1 keeps the timer's lead; 12 ms comes after the Pi test
        audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
        hdmi_audio_dma_irq_enable(1);
    }
    __asm__ volatile("msr daifclr, #2" ::: "memory");   // IRQs on from here (outside AUDIO_LOCK)
    return 0;
}
void audio_dma_irq_stop(void)
{
    AUDIO_LOCK;
    hdmi_audio_dma_irq_enable(0);
    irq_mode = 0;
    audio_lead = AUDIO_LEAD_FRAMES;
    audio_stream_ahead = 0;
}
int audio_timer_start(void)
{
    if (!hw) return -1;
    {
        AUDIO_LOCK;
        last_irq_t = now_ticks();
        irq_mode = 1;
        audio_lead = AUDIO_LEAD_IRQ_FRAMES;
        audio_stream_ahead = AUDIO_STREAM_AHEAD_FRAMES;
        timer_rearm();
    }
    __asm__ volatile("msr daifclr, #2" ::: "memory");   // IRQs on from here (outside AUDIO_LOCK)
    return 0;
}
#endif

void audio_silence(void)
{
    AUDIO_LOCK;
    if (!hw) return;
    uint64_t from = abs_pos + MARGIN;
    if (wr_abs > from) put_ring(from, 0, (uint32_t)(wr_abs - from));
    wr_abs = from;
}

// Low latency for a voice that just started (UI sound, a stream that was
// starved): instead of waiting for the next written-ahead block (up to
// AUDIO_LEAD_FRAMES = 48 ms late), mix it on top of what is already in the
// ring from ~2 ms after the DMA position. The voice then simply continues
// in the regular mix from wr_abs.
//
// A stream that ran dry only because the mixer works 48 ms ahead (games and
// the shell keep less than that queued) is not a new start: its refill must
// continue at the frame where its previous audio ends (end_abs), or every
// write would land at "DMA + 2 ms", on top of or apart from the last one -
// the "bitty" sound. Only when the DMA has already passed end_abs is there a
// real gap, and then the stream restarts at DMA + 2 ms.
static void late_mix(int i)
{
    struct voice *p = &v[i];
    uint64_t at = abs_pos + INJECT_MARGIN, limit = wr_abs;
    if (p->type == V_STREAM && p->priming) return;
    if (p->state != AXS_PLAYING || voice_held(p)) return;
    if (p->type == V_STREAM) {
        if (p->end_abs >= at) at = p->end_abs;
        if (p->starved && p->end_abs) {                // refilled after running dry
            if (p->end_abs >= abs_pos + INJECT_MARGIN) { stream_joins++; p->joins++; }
            else { stream_gaps++; p->late_gaps++; }
        }
        p->starved = 0;
        if (audio_stream_ahead && abs_pos + audio_stream_ahead < limit) limit = abs_pos + audio_stream_ahead;
    }
    while (at < limit && p->type != V_FREE && p->state == AXS_PLAYING && !voice_held(p)) {
        int32_t acc[MIX_CHUNK * 2];
        int16_t out[MIX_CHUNK * 2];
        uint32_t k = (uint32_t)(limit - at);
        if (k > MIX_CHUNK) k = MIX_CHUNK;
        for (uint32_t j = 0; j < 2 * k; j++) acc[j] = 0;
        int g = muted && p->owner && audio_owner_unmuted && audio_owner_unmuted(p->owner) ? master * 256 : gain_cur;
        uint32_t got = mix_voice_counted(p, acc, k);
        if (p->type == V_STREAM && got < k) p->starved = 1;
        if (!got) break;
        if (p->type == V_STREAM) p->end_abs = at + got;
        k = got;
        for (uint32_t j = 0; j < k; j++) {
            unsigned r = (unsigned)((at + j) % HDA_RING_FRAMES);
            for (int c = 0; c < 2; c++) {
                int64_t x = shadow[2 * r + c] + ((int64_t)acc[2 * j + c] * g >> 16);
                out[2 * j + c] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
        }
        put_ring(at, out, k);
        at += k;
    }
}

static void inject(int i)
{
    if (!hw || !pumps || v[i].type == V_FREE || muted) return;    // (pump not running yet: nothing written ahead)
    pump(0);                                           // fresh DMA position (also refills streams)
    if (v[i].type == V_SAMPLE || v[i].type == V_TONE) late_mix(i);
}

void audio_set_master(int vol) { AUDIO_LOCK; master = vol < 0 ? 0 : vol > AUDIO_VOL_MAX ? AUDIO_VOL_MAX : vol; }
int  audio_master(void) { return master; }
void audio_mute(int on) { AUDIO_LOCK; muted = on != 0; }
int  audio_muted(void) { return muted; }

// --------------------------------------------------------------- voices --
static int valid(int id, int type) { return id >= 0 && id < AUDIO_KVOICES && v[id].type == type; }

int audio_stream_open(uint32_t rate, uint32_t channels)
{
    AUDIO_LOCK;
    if (rate < 4000 || rate > 192000 || channels < 1 || channels > 2) return -1;
    int i = alloc_voice(0, AUDIO_STREAMS);
    if (i < 0) return -2;
    struct voice *p = &v[i];
    *p = (struct voice){ 0 };
    p->rate = rate; p->channels = channels; p->step = step_for(rate);
    p->src = (const uint8_t *)stream_mem[i];
    p->nframes = AUDIO_STREAM_FRAMES;
    p->fmt = AX_S16; p->bpf = 2 * channels;
    set_gains_now(p, AUDIO_VOL_MAX, 0);
    p->state = AXS_PLAYING;
    p->type = V_STREAM;
    return i;
}

static int stream_write(int id, const int16_t *frames, uint32_t count);
int audio_stream_write(int id, const int16_t *frames, uint32_t count)
{
    AUDIO_LOCK;
    int was_empty = valid(id, V_STREAM) && v[id].tail == v[id].head;
    int was_priming = valid(id, V_STREAM) && v[id].priming;
    int r = stream_write(id, frames, count);
    if (valid(id, V_STREAM)) {
        struct voice *p = &v[id];
        p->offered_frames += count;
        if (r >= 0) {
            p->accepted_frames += (uint32_t)r;
            if ((uint32_t)r < count) p->short_writes++;
        }
        if (capture.info.active && capture.input && capture.info.voice == (uint32_t)id &&
            capture.info.input_rate == p->rate && capture.info.input_channels == p->channels && r > 0) {
            uint32_t bytes = (uint32_t)r * p->bpf;
            uint32_t room = capture.info.input_cap - capture.info.input_bytes;
            if (bytes > room) bytes = room;
            const uint8_t *src = (const uint8_t *)frames;
            for (uint32_t i = 0; i < bytes; i++) capture.input[capture.info.input_bytes + i] = src[i];
            capture.info.input_bytes += bytes;
        }
    }
    if (r > 0 && v[id].paced) pace_written(&v[id], (uint32_t)r);
    if ((was_empty || was_priming) && r > 0 && !v[id].priming) inject(id);   // (re)starts now, not 48 ms later
    return r;
}

// Copies up to `count` frames into the ring after its tail; -> frames taken.
static uint32_t ring_put(struct voice *p, const uint8_t *data, uint32_t count)
{
    uint32_t space = p->nframes - (p->tail - p->head);
    if (count > space) count = space;
    uint32_t at = p->tail % p->nframes, first = p->nframes - at < count ? p->nframes - at : count;
    uint8_t *ring = (uint8_t *)(uintptr_t)p->src;
    for (uint32_t k = 0; k < first * p->bpf; k++) ring[(size_t)at * p->bpf + k] = data[k];
    for (uint32_t k = 0; k < (count - first) * p->bpf; k++) ring[k] = data[(size_t)first * p->bpf + k];
    __atomic_store_n(&p->tail, p->tail + count, __ATOMIC_RELEASE);
    return count;
}

static int stream_write(int id, const int16_t *frames, uint32_t count)
{
    if (!valid(id, V_STREAM)) return -1;
    return (int)ring_put(&v[id], (const uint8_t *)frames, count);
}

int audio_stream_queued(int id) { AUDIO_LOCK; return valid(id, V_STREAM) ? (int)(v[id].tail - v[id].head) : -1; }
int audio_stream_space(int id) { AUDIO_LOCK; return valid(id, V_STREAM) ? (int)(AUDIO_STREAM_FRAMES - (v[id].tail - v[id].head)) : -1; }
void audio_stream_clear(int id)
{
    AUDIO_LOCK;
    if (!valid(id, V_STREAM)) return;
    v[id].head = v[id].tail; v[id].frac = 0; v[id].end_abs = 0;
    v[id].hq_have = v[id].hq_at = 0;
    if (v[id].paced) { v[id].priming = 1; v[id].prime = pace_prime(&v[id]); }
}

void audio_stream_set_paced(int id, uint32_t cap, const char *name)
{
    AUDIO_LOCK;
    if (!valid(id, V_STREAM)) return;
    struct voice *p = &v[id];
    p->paced = 1;
    p->priming = 1;
    p->extra = 288;
    p->cap = cap;
    p->base_step = p->step;
    p->prime = pace_prime(p);
    int n = 0;
    if (name) for (; name[n] && n < (int)sizeof p->name - 1; n++) p->name[n] = name[n];
    p->name[n] = 0;
}
void audio_stream_set_filter_owner(int id, const void *owner)
{
    AUDIO_LOCK;
    if (!valid(id, V_STREAM)) return;
    v[id].fown = owner;
    flt_resync(&v[id]);
    if (osvol_of(owner) != 65536) { set_gains(&v[id]); ramp_to(&v[id], RAMP_MIN); }   // the OS volume of its program
}
void audio_stream_close(int id) { AUDIO_LOCK; if (valid(id, V_STREAM)) v[id].type = V_FREE; }

int audio_capture_start(int voice, uint32_t seconds)
{
    if (!seconds || seconds > 10) return PIN_E_INVAL;
    uint32_t rate, channels;
    {
        AUDIO_LOCK;
        if (voice < 0) {
            for (int i = 0; i < AUDIO_STREAMS; i++) if (valid(i, V_STREAM) && v[i].paced) { voice = i; break; }
        }
        if (!valid(voice, V_STREAM)) return PIN_E_NOENT;
        rate = v[voice].rate; channels = v[voice].channels;
    }
    uint32_t input_cap = seconds * rate * channels * 2, output_cap = seconds * AUDIO_RATE * 4;
    uint8_t *input = malloc(input_cap), *output = malloc(output_cap);
    if (!input || !output) { free(input); free(output); return PIN_E_NOMEM; }
    uint8_t *old_input, *old_output;
    {
        AUDIO_LOCK;
        if (!valid(voice, V_STREAM) || v[voice].rate != rate || v[voice].channels != channels) {
            free(input); free(output); return PIN_E_AGAIN;
        }
        old_input = capture.input; old_output = capture.output;
        capture.input = input; capture.output = output;
        capture.info = (struct audio_capture_info){ 0 };
        capture.info.voice = (uint32_t)voice;
        capture.info.input_rate = rate; capture.info.input_channels = channels;
        capture.info.input_cap = input_cap; capture.info.output_cap = output_cap;
        for (int i = 0; i < 24; i++) capture.info.name[i] = v[voice].name[i];
        capture.info.active = 1;
    }
    free(old_input); free(old_output);
    return 0;
}
void audio_capture_stop(void) { AUDIO_LOCK; capture.info.active = 0; }
void audio_capture_info(struct audio_capture_info *out)
{
    AUDIO_LOCK;
    *out = capture.info;
    int i = (int)out->voice;
    if (valid(i, V_STREAM)) {
        out->offered_frames = v[i].offered_frames; out->accepted_frames = v[i].accepted_frames;
        out->short_writes = v[i].short_writes; out->partial_fills = v[i].partial_fills;
        out->joins = v[i].joins; out->late_gaps = v[i].late_gaps;
    }
}
long audio_capture_read(int input, uint32_t offset, void *out, uint32_t bytes)
{
    AUDIO_LOCK;
    uint32_t len = input ? capture.info.input_bytes : capture.info.output_bytes;
    const uint8_t *src = input ? capture.input : capture.output;
    if (offset >= len || !src) return 0;
    if (bytes > 8192) bytes = 8192;
    if (bytes > len - offset) bytes = len - offset;
    uint8_t *dst = out;
    for (uint32_t i = 0; i < bytes; i++) dst[i] = src[offset + i];
    return bytes;
}

void audio_set_volume(int id, int vol, int pan)
{
    AUDIO_LOCK;
    if (id < 0 || id >= AUDIO_KVOICES || v[id].type == V_FREE) return;
    set_gains_now(&v[id], vol, pan);
}

int audio_play(const int16_t *data, uint32_t frames, uint32_t rate, uint32_t channels,
               int vol, int pan, int loop)
{
    AUDIO_LOCK;
    if (!data || !frames || rate < 4000 || rate > 192000 || channels < 1 || channels > 2) return -1;
    int i = alloc_voice(AUDIO_STREAMS, AUDIO_KVOICES);
    if (i < 0) return -2;
    struct voice *p = &v[i];
    *p = (struct voice){ 0 };
    p->src = (const uint8_t *)data; p->nframes = frames; p->rate = rate; p->channels = channels;
    p->fmt = AX_S16; p->bpf = 2 * channels;
    p->step = step_for(rate); p->loop = loop;
    set_gains_now(p, vol, pan);
    p->state = AXS_PLAYING;
    p->type = V_SAMPLE;
    return i;
}

int audio_play_now(const int16_t *data, uint32_t frames, uint32_t rate, uint32_t channels, int vol, int pan)
{
    AUDIO_LOCK;
    int id = audio_play(data, frames, rate, channels, vol, pan, 0);
    if (id >= 0) inject(id);
    return id;
}

int audio_sample_playing(int id, const int16_t *expected)
{
    AUDIO_LOCK;
    return expected && id >= AUDIO_STREAMS && id < AUDIO_KVOICES && v[id].type == V_SAMPLE &&
           v[id].src == (const uint8_t *)expected;
}

void audio_stop_sample(int id, const int16_t *expected)
{
    AUDIO_LOCK;
    if (!audio_sample_playing(id, expected)) return;
    struct voice *p = &v[id];
    p->gl = p->gr = 0;
    if (!p->cl && !p->cr) { p->type = V_FREE; p->state = AXS_STOPPED; return; }
    ramp_to(p, RAMP_MIN);
    p->after = AXA_STOP;
}

void audio_stop(int id)
{
    AUDIO_LOCK;
    if (id >= AUDIO_STREAMS && id < AUDIO_KVOICES) v[id].type = V_FREE;
}

int audio_playing(int id) { AUDIO_LOCK; return id >= 0 && id < AUDIO_KVOICES && v[id].type != V_FREE; }

int audio_tone_at(uint32_t hz, uint32_t ms, int vol, uint32_t delay_ms)
{
    AUDIO_LOCK;
    int i = alloc_voice(AUDIO_STREAMS, AUDIO_KVOICES);
    if (i < 0 || !hz || !ms) return -1;
    struct voice *p = &v[i];
    *p = (struct voice){ 0 };
    p->dphase = (uint32_t)(((uint64_t)hz << 32) / AUDIO_RATE);
    p->total = p->left = ms * (AUDIO_RATE / 1000);
    p->wait = delay_ms * (AUDIO_RATE / 1000);
    set_gains_now(p, vol, 0);
    p->state = AXS_PLAYING;
    p->type = V_TONE;
    return i;
}

int audio_tone(uint32_t hz, uint32_t ms, int vol) { return audio_tone_at(hz, ms, vol, 0); }

// ------------------------------------------------------------ UI sounds --
// uisnd.c renders the set once (mono 48 kHz, ~100 KB); audio_ui_sound plays
// one with low latency. At most UI_VOICES at once: a new one replaces the
// oldest (rapid d-pad repeats must not pile up).
#define UI_VOICES 3
#define UI_POOL 100000                                 // frames, all sounds (~94k)
static int16_t ui_pool[UI_POOL];
static int16_t *ui_pcm[UISND_COUNT];
static int ui_len[UISND_COUNT], ui_ready, ui_voice[UI_VOICES] = { -1, -1, -1 }, ui_next;

static void ui_render(void)
{
    if (ui_ready) return;
    int at = 0;
    for (int i = 0; i < UISND_COUNT; i++) {
        int n = uisnd_frames(i);
        if (n > 48000 || at + n > UI_POOL) n = 0;      // (never: the set is ~94k frames)
        ui_pcm[i] = ui_pool + at;
        if (n) uisnd_render(i, ui_pcm[i]);
        ui_len[i] = n;
        at += n;
    }
    ui_ready = 1;
}

int audio_ui_sound(int id, int vol)
{
    AUDIO_LOCK;
    if (id < 0 || id >= UISND_COUNT) return -1;
    ui_render();
    int *slot = &ui_voice[ui_next];
    ui_next = (ui_next + 1) % UI_VOICES;
    if (*slot >= 0 && v[*slot].type == V_SAMPLE && v[*slot].src >= (const uint8_t *)ui_pool && v[*slot].src < (const uint8_t *)(ui_pool + UI_POOL))
        audio_stop(*slot);
    if (!ui_len[id]) return -1;
    int i = audio_play(ui_pcm[id], (uint32_t)ui_len[id], UISND_RATE, 1, vol, 0, 0);
    *slot = i;
    if (i >= 0) inject(i);
    return i;
}

// Boot chime (C5 E5 G5 C6, ~1 s) from the UI sound set.
void audio_chime(void) { audio_ui_sound(UISND_BOOT, AUDIO_VOL_MAX); }

// ======================================================== handle voices ==
// Programs' sounds and streams (docs/audio-streams.md). `owner` is the
// program (struct prog *, opaque here). Pointers are checked by abi.c.


static struct voice *vh(const void *owner, int h)
{
    if (h < 0 || !owner) return 0;
    int i = h & 0xFFFF;
    unsigned g = (unsigned)h >> 16;
    if (i < AUDIO_KVOICES || i >= AUDIO_VOICES) return 0;
    struct voice *p = &v[i];
    return p->owner == owner && p->gen == g ? p : 0;
}
static int handle_of(const struct voice *p) { return (int)((uint32_t)p->gen << 16 | (uint32_t)(p - v)); }

static int fmt_ok(const struct pin_audio_fmt *f)
{
    return f && f->rate >= 4000 && f->rate <= 192000 && f->channels >= 1 && f->channels <= 2 &&
           f->format >= AX_S16 && f->format <= AX_U8;
}

// A playing handle voice is about to go at once: its next TAIL_FRAMES are
// mixed now (a copy of it, its gains and pitch as they are) into a tail,
// faded linearly to 0, continuing where its audio ends in the ring (a
// stream's end_abs via late_mix; a sound's at wr_abs). No free tail: it cuts.
static void tail_of(const struct voice *p)
{
    if (p->type != V_STREAM && p->type != V_SAMPLE) return;
    if (p->state != AXS_PLAYING || voice_held(p) || (p->type == V_STREAM && p->priming)) return;
    if (!p->cl && !p->cr) return;                                  // silent already
    int t = -1;
    for (int i = 0; i < AX_TAILS; i++) if (v[AUDIO_VOICES + i].type == V_FREE) { t = i; break; }
    if (t < 0) return;
    struct voice c = *p;
    c.fown = flt_who(p);                                           // (its filter goes on: the tail is as muffled as it was)
    c.owner = 0;                                                   // (no reserve held back, no events)
    c.after = AXA_NONE;
    int32_t acc[TAIL_FRAMES * 2];
    for (int i = 0; i < TAIL_FRAMES * 2; i++) acc[i] = 0;
    uint32_t n = mix_voice(&c, acc, TAIL_FRAMES);
    if (!n) return;
    int16_t *m = tail_mem[t];
    for (uint32_t i = 0; i < n; i++) {
        int64_t env = (int64_t)(n - i) * 65536 / (n + 1);
        for (int k = 0; k < 2; k++) {
            int64_t x = (int64_t)acc[2 * i + k] * env >> 16;
            m[2 * i + k] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
        }
    }
    struct voice *q = &v[AUDIO_VOICES + t];
    *q = (struct voice){ 0 };
    q->rate = AUDIO_RATE; q->channels = 2; q->step = 65536; q->pitch = 65536;
    q->src = (const uint8_t *)m; q->nframes = n; q->fmt = AX_S16; q->bpf = 4;
    q->gl = q->gr = q->cl = q->cr = 65536; q->gstep = 65536;
    q->sound = -1;
    q->state = AXS_PLAYING;
    if (p->type == V_STREAM) { q->head = 0; q->tail = n; q->end_abs = p->end_abs; q->type = V_STREAM; }
    else q->type = V_SAMPLE;
}

// A free handle voice for `owner`: past its limit, or with every voice in
// use, its (then anyone's) quietest sound voice is taken. Streams never are.
static int ax_alloc(const void *owner, int stream)
{
    int mine = 0, streams = 0, fr = -1, fr_unused = -1;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->type == V_FREE) {
            if (fr < 0) fr = i;
            if (!p->owner && fr_unused < 0) fr_unused = i;              // (keeps ended handles readable longer)
            continue;
        }
        if (p->owner == owner) { mine++; if (p->type == V_STREAM) streams++; }
    }
    if (stream && streams >= AX_OWNER_STREAMS) return -1;
    if (fr_unused >= 0) fr = fr_unused;
    if (fr >= 0 && mine < AX_OWNER_VOICES) return fr;
    int best = -1, quiet = 0x7fffffff;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) {
            struct voice *p = &v[i];
            if (p->type != V_SAMPLE || !p->owner || (pass == 0 && p->owner != owner)) continue;
            if (pass == 1 && mine >= AX_OWNER_VOICES) continue;
            int g = p->gl > p->gr ? p->gl : p->gr;
            if (g < quiet) { quiet = g; best = i; }
        }
    if (best >= 0) { tail_of(&v[best]); v[best].type = V_FREE; v[best].state = AXS_STOPPED; }
    return best;
}

static void voice_cfg(struct voice *p, const struct pin_voice_cfg *c)
{
    static const struct pin_voice_cfg def;
    if (!c) c = &def;
    p->vflags = c->flags & ~(AX_GROUP_HELD | AX_FX_MASK);
    p->vol = c->volume > 0 ? (c->volume > 65536 ? 65536 : c->volume) : 65536;
    p->pan = c->pan;
    uint32_t pt = c->pitch ? c->pitch : 65536;
    p->pitch = pt < 16384 ? 16384 : pt > 262144 ? 262144 : pt;
    set_gains(p);
    if (c->fade_in_ms) { p->cl = p->cr = 0; ramp_to(p, c->fade_in_ms * 48); }
    else { p->cl = p->gl; p->cr = p->gr; p->gstep = 1; }
}

static int sound_load(const void *owner, const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f, int owned)
{
    AUDIO_LOCK;
    if (!owner || !pcm || !fmt_ok(f)) return PIN_E_INVAL;
    uint32_t bpf = (uint32_t)bytes_per_sample(f->format) * f->channels;
    if (bytes < bpf) return PIN_E_INVAL;
    int n = 0, fr = -1;
    for (int i = 0; i < AX_SOUNDS; i++) {
        if (snd[i].owner == owner) n++;
        else if (!snd[i].owner && fr < 0) fr = i;
    }
    if (fr < 0 || n >= AX_OWNER_SOUNDS) return PIN_E_NOMEM;
    struct sound *s = &snd[fr];
    s->owner = owner;
    s->gen = (uint16_t)((s->gen + 1) & 0x7FFF);
    if (!s->gen) s->gen = 1;
    s->data = pcm; s->frames = bytes / bpf; s->rate = f->rate; s->channels = f->channels;
    s->fmt = f->format; s->bpf = bpf;
    s->owned_bytes = owned ? bytes : 0;
    return (int)((uint32_t)s->gen << 16 | (uint32_t)fr);
}
int ax_sound_load(const void *owner, const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f)
{
    return sound_load(owner, pcm, bytes, f, 0);
}
int ax_sound_load_file_memory(const void *owner, const void *file, uint32_t bytes)
{
    if (!owner) return PIN_E_INVAL;
    struct sound_file_pcm pcm;
    int r = sound_file_decode(file, bytes, &pcm);
    if (r) return r;
    r = sound_load(owner, pcm.data, pcm.bytes, &pcm.fmt, 1);
    if (r < 0) free(pcm.data);
    return r;
}
uint64_t ax_owner_bytes(const void *owner)
{
    AUDIO_LOCK;
    uint64_t bytes = 0;
    for (int i = 0; i < AX_SOUNDS; i++) if (snd[i].owner == owner) bytes += snd[i].owned_bytes;
    for (unsigned i = 1; i < 128; i++) if (effects[i].owner == owner) bytes += sizeof(struct audio_echo);
    return bytes; // owned PCM/effects; ordinary borrowed PCM already belongs to app memory
}

static struct sound *sh(const void *owner, int h)
{
    if (h < 0 || !owner) return 0;
    int i = h & 0xFFFF;
    if (i >= AX_SOUNDS) return 0;
    return snd[i].owner == owner && snd[i].gen == ((unsigned)h >> 16) ? &snd[i] : 0;
}

int ax_sound_free(const void *owner, int h)
{
    AUDIO_LOCK;
    struct sound *s = sh(owner, h);
    if (!s) return PIN_E_INVAL;
    int k = (int)(s - snd);
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++)            // its voices stop now (the PCM may go)
        if (v[i].owner == owner && v[i].sound == k) { tail_of(&v[i]); echo_drop(&v[i]); v[i].type = V_FREE; v[i].state = AXS_STOPPED; v[i].sound = -1; }
    if (s->owned_bytes) free((void *)s->data);
    s->owned_bytes = 0; s->owner = 0;
    return 0;
}

int ax_play(const void *owner, int sh_, const struct pin_voice_cfg *c)
{
    AUDIO_LOCK;
    struct sound *s = sh(owner, sh_);
    if (!s) return PIN_E_INVAL;
    if (c && c->effect > PIN_AUDIO_EFFECT_ECHO) return PIN_E_NOTSUP;
    struct audio_echo *echo = c && c->effect ? calloc(1, sizeof *echo) : 0;
    if (c && c->effect && !echo) return PIN_E_NOMEM;
    int i = ax_alloc(owner, 0);
    if (i < 0) { free(echo); return PIN_E_NOMEM; }
    struct voice *p = &v[i];
    echo_drop(p);
    uint16_t gen = (uint16_t)((p->gen + 1) & 0x7FFF);
    *p = (struct voice){ 0 };
    p->gen = gen ? gen : 1;
    p->owner = owner;
    p->sound = (int)(s - snd);
    p->src = s->data; p->nframes = s->frames; p->rate = s->rate; p->channels = s->channels;
    p->fmt = s->fmt; p->bpf = s->bpf;
    voice_cfg(p, c);
    if (echo_adopt(p, echo)) { free(echo); p->owner = 0; return PIN_E_NOMEM; }
    flt_resync(p);
    p->loop = (p->vflags & PIN_VOICE_LOOP) != 0;
    if (c && c->loop_end && c->loop_end <= s->frames && c->loop_start < c->loop_end) { p->loop_start = c->loop_start; p->loop_end = c->loop_end; }
    p->base_step = step_for(p->rate);
    p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16);
    p->state = (p->vflags & PIN_VOICE_PAUSED) ? AXS_PAUSED : AXS_PLAYING;
    p->type = V_SAMPLE;
    if (p->state == AXS_PLAYING) inject(i);                       // ~2 ms latency, not the lead
    return handle_of(p);
}

static int stream_create(const void *owner, const struct pin_stream_cfg *c, struct aenc *a)
{
    AUDIO_LOCK;
    if (!a && (!owner || !c || !fmt_ok(&c->fmt) || !c->ring || c->ring_bytes < 1024 || c->ring_bytes > (64u << 20)))
        return PIN_E_INVAL;
    if (c->voice.effect > PIN_AUDIO_EFFECT_ECHO) return PIN_E_NOTSUP;
    if (a) {
        int n = 0;
        for (int k = AUDIO_KVOICES; k < AUDIO_VOICES; k++) if (v[k].type == V_STREAM && v[k].enc) n++;
        if (n >= ENC_STREAMS) return PIN_E_NOMEM;
    }
    struct audio_echo *echo = c->voice.effect ? calloc(1, sizeof *echo) : 0;
    if (c->voice.effect && !echo) return PIN_E_NOMEM;
    int i = ax_alloc(owner, 1);
    if (i < 0) { free(echo); return PIN_E_NOMEM; }
    struct voice *p = &v[i];
    echo_drop(p);
    uint16_t gen = (uint16_t)((p->gen + 1) & 0x7FFF);
    *p = (struct voice){ 0 };
    p->gen = gen ? gen : 1;
    p->owner = owner;
    p->sound = -1;
    if (a) {                                                         // rate: from the first decoded frame
        p->enc = a;
        p->rate = 0; p->channels = 2; p->fmt = AX_S16; p->bpf = 4;
        p->src = (const uint8_t *)a->pcm;
        p->nframes = ENC_PCM_FRAMES;
    } else {
        p->rate = c->fmt.rate; p->channels = c->fmt.channels; p->fmt = c->fmt.format;
        p->bpf = (uint32_t)bytes_per_sample(p->fmt) * p->channels;
        p->src = (const uint8_t *)(uintptr_t)c->ring;
        p->nframes = c->ring_bytes / p->bpf;
    }
    voice_cfg(p, &c->voice);
    p->vflags |= c->flags & ~(AX_FX_MASK | AX_GROUP_HELD);
    if (echo_adopt(p, echo)) { free(echo); p->owner = 0; return PIN_E_NOMEM; }
    flt_resync(p);
    if (a) p->vflags &= ~(PIN_STREAM_RESUME | PIN_STREAM_FOLLOW);
    p->low = c->low_water_ms * 48;
    p->start = (c->start_ms ? c->start_ms : a ? 250 : c->low_water_ms) * 48;
    if (!p->start) p->start = 1;
    if (a) { if (p->start > 36000) p->start = 36000; }
    else if (p->start > p->nframes * 3 / 4 * (uint64_t)AUDIO_RATE / p->rate) p->start = (uint32_t)(p->nframes * 3 / 4 * (uint64_t)AUDIO_RATE / p->rate);
    p->need_armed = 1;
    p->base_step = a ? 0 : step_for(p->rate);
    p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16);
    if (p->vflags & PIN_STREAM_RESUME) {                             // the jitter buffer (8d13840)
        p->paced = 1; p->priming = 1; p->extra = 288;
        p->prime_fixed = c->start_ms || c->low_water_ms ? p->start : 0;
        p->base_step = p->step;
        p->prime = pace_prime(p);
        p->topup = !(p->vflags & PIN_STREAM_FOLLOW);
    }
    p->state = (p->vflags & PIN_VOICE_PAUSED) ? AXS_PAUSED : p->paced ? AXS_PLAYING : AXS_STARTING;
    p->type = V_STREAM;
    return handle_of(p);
}

int ax_stream_create(const void *owner, const struct pin_stream_cfg *c)
{
    if (!c || c->fmt.format < PIN_AUDIO_ENC_MP3 || c->fmt.format > PIN_AUDIO_ENC_OPUS) return stream_create(owner, c, 0);
    if (!owner || !c->ring || c->ring_bytes < 16384 || c->ring_bytes > (64u << 20)) return PIN_E_INVAL;
    if (!enc_supported(c->fmt.format) || c->voice.effect > PIN_AUDIO_EFFECT_ECHO) return PIN_E_NOTSUP;
    struct aenc *a = calloc(1, sizeof *a);                          // (outside the lock)
    if (!a || !(a->dec = enc_new(c->fmt.format))) { free(a); return PIN_E_NOMEM; }
    a->cring = (const uint8_t *)(uintptr_t)c->ring;
    a->csize = c->ring_bytes;
    int r = stream_create(owner, c, a);
    if (r < 0) { enc_free(a->dec); free(a); }
    return r;
}

int ax_stream_mark(const void *owner, int h, uint32_t kind, uint32_t id)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p || p->type != V_STREAM || (kind != PIN_MARK_TRACK && kind != PIN_MARK_EVENT)) return PIN_E_INVAL;
    struct aenc *a = p->enc;
    if (a) {
        if (a->ncm >= 8) return PIN_E_NOMEM;
        a->cm[a->ncm].at = a->ctail; a->cm[a->ncm].kind = kind; a->cm[a->ncm].id = id;
        a->ncm++;
        return 0;
    }
    if (p->npm >= 8) return PIN_E_NOMEM;
    pm_push(p, p->tail, kind, id, 0);
    return 0;
}

int64_t ax_stream_write(const void *owner, int h, const void *data, uint32_t bytes)
{
    struct voice *p;
    uint32_t space, bpf;
    {
        AUDIO_LOCK;
        p = vh(owner, h);
        if (!p || p->type != V_STREAM || (!data && bytes)) return PIN_E_INVAL;
        if (p->enc) {                                               // compressed bytes into the program's ring
            struct aenc *a = p->enc;
            if (a->cend) return PIN_E_INVAL;
            uint32_t sp = a->csize - (uint32_t)(a->ctail - a->chead), n = bytes < sp ? bytes : sp;
            uint64_t t = a->ctail;
            uint32_t at = (uint32_t)(t % a->csize), first = a->csize - at < n ? a->csize - at : n;
            uint8_t *ring = (uint8_t *)(uintptr_t)a->cring;
            const uint8_t *d = (const uint8_t *)data;
            for (uint32_t k = 0; k < first; k++) ring[at + k] = d[k];     // (under the lock: the decoder may
            for (uint32_t k = first; k < n; k++) ring[k - first] = d[k];  //  run on core 0 at any time)
            __atomic_store_n(&a->ctail, t + n, __ATOMIC_RELEASE);
            return n;
        }
        bpf = p->bpf;
        space = p->nframes - (p->tail - p->head);
    }
    uint32_t n = bytes / bpf;
    if (n > space) n = space;
    if (!n) return 0;
    // the copy runs unlocked: the mixer only moves head (frees space)
    uint32_t at = p->tail % p->nframes, first = p->nframes - at < n ? p->nframes - at : n;
    uint8_t *ring = (uint8_t *)(uintptr_t)p->src;
    const uint8_t *d = (const uint8_t *)data;
    for (size_t k = 0; k < (size_t)first * bpf; k++) ring[(size_t)at * bpf + k] = d[k];
    for (size_t k = 0; k < (size_t)(n - first) * bpf; k++) ring[k] = d[(size_t)first * bpf + k];
    AUDIO_LOCK;
    if (vh(owner, h) != p) return PIN_E_INVAL;
    int was_empty = p->tail == p->head || p->starved, was_priming = p->priming, was_starting = p->state == AXS_STARTING;
    __atomic_store_n(&p->tail, p->tail + n, __ATOMIC_RELEASE);
    if (p->paced) pace_written(p, n);
    if (p->state == AXS_STARTING) tick(p);
    if (p->state == AXS_PLAYING && !voice_held(p) && (was_empty || was_priming || was_starting) && !p->priming) inject((int)(p - v));
    return (int64_t)n * bpf;
}

int64_t ax_stream_queued(const void *owner, int h)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p || p->type != V_STREAM) return PIN_E_INVAL;
    if (p->enc) return (int64_t)(p->enc->ctail - p->enc->chead);
    return (int64_t)(p->tail - p->head) * p->bpf;
}

int ax_stream_end(const void *owner, int h)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p || p->type != V_STREAM) return PIN_E_INVAL;
    if (p->enc) { p->enc->cend = 1; return 0; }                    // ended once the decoder has used it all
    p->ended = 1;
    if (p->paced) { p->paced = 0; if (p->priming) { p->priming = 0; p->state = AXS_STARTING; } p->step = p->base_step; }
    if (p->tail == p->head && (p->state == AXS_STARTING || (p->state == AXS_PLAYING && p->end_abs <= abs_pos))) drained(p);
    return 0;
}

int ax_stream_flush(const void *owner, int h)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p || p->type != V_STREAM) return PIN_E_INVAL;
    echo_clear(p);
    p->head = p->tail;
    p->frac = 0; p->fading = 0; p->ended = 0; p->end_abs = 0; p->starved = 0;
    p->hq_have = p->hq_at = 0;
    p->npm = 0;
    if (p->enc) {                                                    // a seek: the decoder resyncs
        struct aenc *a = p->enc;
        a->chead = a->ctail; a->ncm = 0; a->cend = 0;
        enc_seek(a->dec);
        if (a->rate && a->rate != p->rate) { p->rate = a->rate; p->base_step = step_for(p->rate); p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16); }
    }
    if (p->paced) { p->priming = 1; p->prime = pace_prime(p); p->prime_since = 0; }
    else if (p->state == AXS_PLAYING) p->state = AXS_STARTING;   // re-primes to its start level (a seek)
    p->need_armed = 1;
    return 0;
}

int ax_stream_play_buffer(const void *owner, const void *data, uint32_t bytes, const struct pin_audio_fmt *f,
                          const struct pin_voice_cfg *c)
{
    if (!data || !fmt_ok(f)) return PIN_E_INVAL;
    uint32_t bpf = (uint32_t)bytes_per_sample(f->format) * f->channels;
    struct pin_stream_cfg sc = { 0 };
    sc.size = sizeof sc;
    sc.fmt = *f;
    sc.ring = (uint64_t)(uintptr_t)data;
    sc.ring_bytes = bytes / bpf * bpf;
    if (c) sc.voice = *c;
    sc.flags = PIN_VOICE_PAUSED;
    AUDIO_LOCK;
    int h = ax_stream_create(owner, &sc);
    if (h < 0) return h;
    struct voice *p = vh(owner, h);
    p->tail = p->nframes;                                          // the data is already the whole ring
    p->ended = 1;
    p->vflags = (p->vflags & ~PIN_VOICE_PAUSED) | (c ? (c->flags & PIN_VOICE_PAUSED) : 0);
    if (!(p->vflags & PIN_VOICE_PAUSED)) { p->state = AXS_PLAYING; p->end_abs = 0; inject((int)(p - v)); }
    return h;
}

static void stream_restart(struct voice *p)
{
    echo_clear(p);
    p->ended = 0; p->fading = 0; p->end_abs = 0; p->starved = 0; p->need_armed = 1;
    if (p->paced) { p->state = AXS_PLAYING; p->priming = 1; p->prime = pace_prime(p); p->prime_since = 0; }
    else p->state = AXS_STARTING;
}

int ax_group_set(const void *owner, uint32_t group, uint32_t op, int32_t value, uint32_t ramp_ms)
{
    if (!owner || group > 3 || ramp_ms > 60000 || value < 0 ||
        (op == PIN_AUDIO_GROUP_PAUSE ? value > 1 : value > 65536) ||
        (op != PIN_AUDIO_GROUP_VOLUME && op != PIN_AUDIO_GROUP_PAUSE && op != PIN_AUDIO_GROUP_DUCK)) return PIN_E_INVAL;
    AUDIO_LOCK;
    struct group_values *g = owner_groups(owner, 1);
    if (!g) return PIN_E_NOMEM;
    if (op == PIN_AUDIO_GROUP_VOLUME) g->volume[group] = (uint32_t)value;
    else if (op == PIN_AUDIO_GROUP_DUCK) g->duck[group] = (uint32_t)value;
    else g->paused[group] = (uint32_t)value;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->owner != owner || ((p->vflags >> 8) & 3) != group) continue;
        if (op == PIN_AUDIO_GROUP_PAUSE) {
            if (value) {
                if (p->after != AXA_NONE) continue; // finish an individual pause/stop already in progress
                if (p->state == AXS_PLAYING && !voice_held(p) &&
                    (p->type != V_STREAM || out_level(p))) {
                    p->gl = p->gr = 0; group_ramp_to(p, ramp_ms * 48); p->after = AXA_GROUP_PAUSE;
                } else p->vflags |= AX_GROUP_HELD;
                continue;
            }
            p->vflags &= ~AX_GROUP_HELD;
            if (p->after == AXA_GROUP_PAUSE) p->after = AXA_NONE;
            p->end_abs = 0; p->starved = 0;
        }
        if (p->after == AXA_NONE && p->state != AXS_PAUSED) { set_gains(p); group_ramp_to(p, ramp_ms * 48); }
    }
    return 0;
}

int ax_voice_ctl(const void *owner, int h, uint32_t op, int32_t value, uint32_t ramp_ms)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p) return PIN_E_INVAL;
    uint32_t rf = ramp_ms * 48;
    int stream = p->type == V_STREAM;
    if (p->type == V_FREE && op != PIN_VOICE_OP_PLAY) return op == PIN_VOICE_OP_STOP ? 0 : PIN_E_INVAL;   // an ended sound voice
    switch (op) {
    case PIN_VOICE_OP_PLAY:
        if (p->type == V_FREE) {                                     // an ended sound voice: again, from the start
            if (p->sound < 0 || snd[p->sound].owner != owner) return PIN_E_INVAL;
            echo_clear(p);
            flt_resync(p);
            p->pos = 0; p->frac = 0; p->after = AXA_NONE;
            set_gains(p); p->cl = p->gl; p->cr = p->gr;
            p->state = AXS_PLAYING; p->type = V_SAMPLE;
            inject((int)(p - v));
            return 0;
        }
        if (p->state == AXS_PAUSED) return ax_voice_ctl(owner, h, PIN_VOICE_OP_RESUME, 0, ramp_ms);
        if (stream && (p->state == AXS_STOPPED || p->state == AXS_DRAINED)) {
            p->after = AXA_NONE; set_gains(p); p->cl = p->gl; p->cr = p->gr;
            stream_restart(p);
            tick(p);
        }
        return 0;
    case PIN_VOICE_OP_PAUSE:
        if (p->state != AXS_PLAYING && p->state != AXS_STARTING) return 0;
        if (p->state == AXS_STARTING || voice_held(p)) { p->state = AXS_PAUSED; p->cl = p->cr = 0; return 0; }
        p->gl = p->gr = 0; ramp_to(p, rf); p->after = AXA_PAUSE;
        return 0;
    case PIN_VOICE_OP_RESUME:
        if (p->state != AXS_PAUSED && p->after != AXA_PAUSE) return 0;
        p->after = AXA_NONE;
        set_gains(p); ramp_to(p, rf);
        if (p->state == AXS_PAUSED) {
            p->end_abs = 0; p->starved = 0;
            p->state = stream && !p->paced && out_level(p) < p->start && !p->ended ? AXS_STARTING : AXS_PLAYING;
        }
        return 0;
    case PIN_VOICE_OP_STOP:
        if (p->state == AXS_PLAYING && !voice_held(p) && (p->cl || p->cr)) { p->gl = p->gr = 0; ramp_to(p, rf); p->after = AXA_STOP; }
        else { p->after = AXA_STOP; ramp_done(p); }
        return 0;
    case PIN_VOICE_OP_VOLUME:
        p->vol = value < 0 ? 0 : value > 65536 ? 65536 : value;
        if (p->after == AXA_NONE && p->state != AXS_PAUSED) { set_gains(p); ramp_to(p, rf); }
        return 0;
    case PIN_VOICE_OP_PAN:
        p->pan = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
        if (p->after == AXA_NONE && p->state != AXS_PAUSED) { set_gains(p); ramp_to(p, rf); }
        return 0;
    case PIN_VOICE_OP_PITCH: {
        if (p->paced) return PIN_E_NOTSUP;                          // (the jitter buffer owns its speed)
        uint32_t pt = value > 0 ? (uint32_t)value : 65536;
        p->pitch = pt < 16384 ? 16384 : pt > 262144 ? 262144 : pt;
        p->step = (uint32_t)((uint64_t)p->base_step * p->pitch >> 16);
        return 0;
    }
    case PIN_VOICE_OP_LOOP:
        if (stream) return PIN_E_INVAL;
        p->loop = value != 0;
        return 0;
    case PIN_VOICE_OP_EFFECT_PARAM:
        return PIN_E_NOTSUP;
    }
    return PIN_E_INVAL;
}

// Has owner a voice that is playing (or starting)? bgsched.c: a background
// instance with music keeps its ticks under overlays (docs/media-session.md).
// Underruns of owner's streams so far (voices it holds now): what a
// background player's deadline boost is measured by (bgsched.c, perf).
uint32_t ax_owner_underruns(const void *owner)
{
    AUDIO_LOCK;
    uint32_t n = 0;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++)
        if (v[i].owner == owner && v[i].type == V_STREAM) n += v[i].underruns;
    return n;
}
int ax_owner_playing(const void *owner)
{
    AUDIO_LOCK;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++)
        if (v[i].owner == owner && v[i].type != V_FREE && !voice_held(&v[i]) &&
            (v[i].state == AXS_PLAYING || v[i].state == AXS_STARTING)) return 1;
    return 0;
}

// Does owner play something that lasts now: a stream (its own or a kernel
// stream it feeds) that has sound to put out, or a looping sound? One-shot
// sounds (UI clicks) do not count. volkeys.c: what the volume keys follow.
int ax_owner_streaming(const void *owner)
{
    AUDIO_LOCK;
    if (!owner) return 0;
    for (int i = 0; i < AUDIO_VOICES; i++) {
        const struct voice *p = &v[i];
        if (p->type == V_FREE || flt_who(p) != owner || !flt_sounding(p)) continue;
        if (p->type == V_STREAM || (p->type == V_SAMPLE && p->loop)) return 1;
    }
    return 0;
}

// AUDIO_LOCK held. Re-target voices once per change, outside the sample loop.
static void owner_retarget(const void *owner, uint32_t ramp_ms)
{
    for (int i = 0; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->type == V_FREE || flt_who(p) != owner) continue;
        if (p->after != AXA_NONE || p->state == AXS_PAUSED) continue;  // resume picks up the new gain
        set_gains(p);
        if (p->gstep >= 0) ramp_to(p, ramp_ms * 48);
    }
}

static struct osvol_owner *volume_slot(const void *owner, int create)
{
    struct osvol_owner *slot = 0;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) {
        if (osvol_owners[i].owner == owner) return &osvol_owners[i];
        if (!osvol_owners[i].owner && !slot) slot = &osvol_owners[i];
    }
    if (!create || !slot) return 0;
    *slot = (struct osvol_owner){owner, 65536, 0};
    return slot;
}

int ax_owner_volume(const void *owner, uint32_t gain, uint32_t ramp_ms)
{
    if (!owner) return PIN_E_INVAL;
    if (gain > 65536) gain = 65536;
    AUDIO_LOCK;
    struct osvol_owner *slot = volume_slot(owner, gain != 65536);
    if (!slot) return gain == 65536 ? 0 : PIN_E_NOMEM;
    slot->gain = gain;
    if (!slot->media) {
        owner_retarget(owner, ramp_ms);
        if (gain == 65536) slot->owner = 0;
    }
    return 0;
}

void ax_media_owner(const void *owner, int enabled)
{
    if (!owner) return;
    AUDIO_LOCK;
    struct osvol_owner *slot = volume_slot(owner, enabled);
    if (!slot || slot->media == !!enabled) return;
    slot->media = !!enabled;
    if (media_gain != slot->gain) owner_retarget(owner, 20);
    if (!enabled && slot->gain == 65536) slot->owner = 0;
}

void ax_media_volume(uint32_t gain)
{
    AUDIO_LOCK;
    if (gain > 65536) gain = 65536;
    if (gain == media_gain) return;
    media_gain = gain;
    for (int i = 0; i < AX_GROUP_OWNERS; i++)
        if (osvol_owners[i].owner && osvol_owners[i].media)
            owner_retarget(osvol_owners[i].owner, 20);
}

uint32_t ax_owner_volume_get(const void *owner) { AUDIO_LOCK; return osvol_of(owner); }

int ax_voice_state(const void *owner, int h, struct pin_voice_state *o)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p || !o) return PIN_E_INVAL;
    struct pin_voice_state s = { 0 };
    s.state = p->type == V_FREE ? AXS_STOPPED : p->state == AXS_PLAYING && p->priming ? AXS_STARTING : (uint32_t)p->state;
    if (p->type == V_STREAM) s.queued_bytes = p->enc ? (uint32_t)(p->enc->ctail - p->enc->chead) : (p->tail - p->head) * p->bpf;
    s.frames_played = p->played;
    s.underruns = p->underruns;
    s.low_water_ms = p->low / 48;
    s.marks_played = p->marks_played;
    s.last_mark = p->last_mark;
    *o = s;
    return 0;
}

int ax_voice_destroy(const void *owner, int h)
{
    AUDIO_LOCK;
    struct voice *p = vh(owner, h);
    if (!p) return PIN_E_INVAL;
    tail_of(p);                                                   // its last 5 ms, faded, from kernel memory
    echo_drop(p);
    enc_drop(p);
    p->type = V_FREE; p->owner = 0; p->state = AXS_STOPPED;       // now: the ring may be freed after this
    return 0;
}

void ax_owner_gone(const void *owner)
{
    AUDIO_LOCK;
    if (!owner) return;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++)
        if (v[i].owner == owner) { tail_of(&v[i]); echo_drop(&v[i]); enc_drop(&v[i]); v[i].type = V_FREE; v[i].owner = 0; v[i].state = AXS_STOPPED; }
    for (int i = 0; i < AX_SOUNDS; i++) if (snd[i].owner == owner) {
        if (snd[i].owned_bytes) free((void *)snd[i].data);
        snd[i].owned_bytes = 0; snd[i].owner = 0;
    }
    for (int i = 0; i < AX_GROUP_OWNERS; i++) if (group_owners[i].owner == owner) group_owners[i].owner = 0;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) if (flt_owners[i].owner == owner) flt_owners[i].owner = 0;   // the next program in its slot starts open
    for (int i = 0; i < AX_GROUP_OWNERS; i++) if (osvol_owners[i].owner == owner) osvol_owners[i].owner = 0;   // ... and at full OS volume
    for (int i = 0; i < AUDIO_KVOICES; i++) if (v[i].fown == owner) { v[i].fown = 0; v[i].flt = (struct ax_flt){ 0 }; }
}

void ax_owner_hold(const void *owner, int on)
{
    AUDIO_LOCK;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->owner != owner || p->held == (on != 0)) continue;
        p->held = on != 0;
        if (!on) { p->end_abs = 0; p->starved = 0; p->cl = p->cr = 0; ramp_to(p, RAMP_MIN); flt_resync(p); }   // fades back in, filtered as its program is now
    }
}

// ---- the owner filter: control (docs/audio-filter.md) ----------------------
// Kernel and shell only: a program cannot reach these and is not told.
static int owner_filter(const void *owner, uint32_t mode, uint32_t ramp_ms, int paused)
{
    if (!owner || mode > AX_FILTER_CLOSED || ramp_ms > 60000) return PIN_E_INVAL;
    if (audio_filter_settings_apply) audio_filter_settings_apply();      // the stored tuning, if it changed
    int exempt = mode != AX_FILTER_OPEN && audio_filter_policy_exempt && audio_filter_policy_exempt(owner);
    AUDIO_LOCK;
    flt_owners_tidy();
    struct flt_owner *o = flt_owner_find(owner, 0);
    if (mode != AX_FILTER_OPEN && (exempt || (o && o->exempt))) return 0;   // media programs are left as they are
    if (!o) {
        if (mode == AX_FILTER_OPEN) return 0;                            // open already
        if (!(o = flt_owner_find(owner, 1))) return PIN_E_NOMEM;
    }
    int32_t pos, gain;
    flt_owner_now(o, &pos, &gain);
    uint32_t frames = (ramp_ms ? ramp_ms : flt_ramp_ms) * 48;
    if (frames < RAMP_MIN) frames = RAMP_MIN;
    o->pos0 = pos; o->g0 = gain;
    flt_mode_target(mode, &o->pos1, &o->g1);
    o->t0 = flt_now; o->total = frames; o->mode = (uint8_t)mode;
    for (int i = 0; i < AUDIO_VOICES; i++) {
        struct voice *p = &v[i];
        if (p->type == V_FREE || flt_who(p) != owner) continue;
        if (paused && p->type == V_STREAM && !p->enc && !p->ended && flt_sounding(p)) {
            // The program is stopped and this stream lives on what it wrote:
            // sweep it shut inside the audio it still has, or it would end
            // with a click part of the way down.
            uint64_t q = (uint64_t)(p->tail - p->head) * 65536 / (p->step ? p->step : 65536);
            q = q > 160 ? q - 160 : 0;                                   // (the 2 ms a stream keeps back, and a margin)
            flt_target(&p->flt, 0, 0, q > 2880 ? 2880 : q < 16 ? 16 : (uint32_t)q);
            p->flt_seen = flt_now;
            continue;
        }
        flt_retarget(p, o->pos1, o->g1, frames);
    }
    return 0;
}
int ax_owner_filter(const void *owner, uint32_t mode, uint32_t ramp_ms) { return owner_filter(owner, mode, ramp_ms, 0); }
int ax_owner_filter_paused(const void *owner, uint32_t ramp_ms) { return owner_filter(owner, AX_FILTER_MUFFLED, ramp_ms, 1); }

int ax_owner_filter_mode(const void *owner)
{
    AUDIO_LOCK;
    struct flt_owner *o = flt_owner_find(owner, 0);
    return o ? o->mode : AX_FILTER_OPEN;
}

// Media / music programs: never muffled or shut. Setting it opens the filter.
int ax_owner_filter_exempt(const void *owner, int on)
{
    if (!owner) return PIN_E_INVAL;
    if (on) owner_filter(owner, AX_FILTER_OPEN, 0, 0);
    AUDIO_LOCK;
    struct flt_owner *o = flt_owner_find(owner, on != 0);
    if (!o) return on ? PIN_E_NOMEM : 0;
    o->exempt = on != 0;
    return 0;
}

// The MUFFLED target. Programs muffled now move to it over 100 ms, so it can
// be tuned by ear. 0 keeps a value.
void ax_filter_tune(uint32_t muffled_hz, uint32_t muffled_gain_q12)
{
    AUDIO_LOCK;
    if (muffled_hz) flt_hz = muffled_hz < AX_FILTER_MIN_HZ ? AX_FILTER_MIN_HZ : muffled_hz > AX_FILTER_MAX_HZ ? AX_FILTER_MAX_HZ : muffled_hz;
    if (muffled_gain_q12) flt_gain_q12 = muffled_gain_q12 < 64 ? 64 : muffled_gain_q12 > 4096 ? 4096 : muffled_gain_q12;
    for (int k = 0; k < AX_GROUP_OWNERS; k++) {
        struct flt_owner *o = &flt_owners[k];
        if (!o->owner || o->mode != AX_FILTER_MUFFLED) continue;
        int32_t pos, gain;
        flt_owner_now(o, &pos, &gain);
        o->pos0 = pos; o->g0 = gain;
        flt_mode_target(AX_FILTER_MUFFLED, &o->pos1, &o->g1);
        o->t0 = flt_now; o->total = 4800;
        for (int i = 0; i < AUDIO_VOICES; i++) {
            struct voice *p = &v[i];
            if (p->type == V_FREE || flt_who(p) != o->owner || (p->flt.on && p->flt.g1 <= 0)) continue;   // (a stream swept shut stays shut)
            flt_retarget(p, o->pos1, o->g1, 4800);
        }
    }
}
void ax_filter_set_ramp(uint32_t ramp_ms)
{
    AUDIO_LOCK;
    flt_ramp_ms = ramp_ms < 5 ? 5 : ramp_ms > 60000 ? 60000 : ramp_ms;
}

void ax_filter_info(struct ax_filter_info *out)
{
    AUDIO_LOCK;
    *out = (struct ax_filter_info){ 0 };
    out->muffled_hz = flt_hz; out->muffled_gain_q12 = flt_gain_q12; out->ramp_ms = flt_ramp_ms;
    for (int i = 0; i < AX_GROUP_OWNERS; i++) {
        if (!flt_owners[i].owner) continue;
        if (flt_owners[i].mode == AX_FILTER_MUFFLED) out->owners_muffled++;
        else if (flt_owners[i].mode == AX_FILTER_CLOSED) out->owners_closed++;
        if (flt_owners[i].exempt) out->owners_exempt++;
    }
    for (int i = 0; i < AUDIO_ALLV; i++) {
        if (v[i].type == V_FREE || !v[i].flt.on) continue;
        if (v[i].flt.closed) out->voices_closed++; else out->voices_filtering++;
    }
    out->frames = flt_stat.frames; out->calls = flt_stat.calls;
    out->mix_us = flt_stat.ticks * 1000000 / tick_hz();
}

// The filter alone on this CPU: ns per stereo frame x 100, over `frames`
// frames of noise at the muffled target (HOST: 0, its clock does not run).
uint32_t ax_filter_bench(uint32_t frames)
{
    struct ax_flt f;
    uint32_t hz, seed = 12345, sum = 0;
    { AUDIO_LOCK; hz = flt_hz; }
    flt_snap(&f, flt_pos_of_hz(hz), FLT_GAIN_ONE / 2);
    if (!frames) frames = 48000;
    if (frames > 480000) frames = 480000;
    uint64_t t0 = now_ticks();
    for (uint32_t i = 0; i < frames; i++) {
        seed = seed * 1664525u + 1013904223u;
        int32_t l = (int16_t)(seed >> 16), r = (int16_t)(seed >> 8);
        flt_frame(&f, &l, &r);
        sum += (uint32_t)(l ^ r);
    }
    uint64_t dt = now_ticks() - t0;
    __asm__ volatile("" :: "r"(sum));                                // (the loop is not optimised away)
    return (uint32_t)(dt * 100000000000ull / tick_hz() / frames);
}

int ax_take_events(const void *owner, struct ax_event *out, int max)
{
    AUDIO_LOCK;
    int n = 0;
    for (int i = AUDIO_KVOICES; i < AUDIO_VOICES && n < max; i++) {
        struct voice *p = &v[i];
        if (p->owner != owner || !__atomic_load_n(&p->evbits, __ATOMIC_ACQUIRE)) continue;
        if (n + 6 > max) break;
        uint32_t b = __atomic_exchange_n(&p->evbits, 0, __ATOMIC_ACQ_REL);
        if (b & AXE_MARK) { for (int k = 0; k < p->nfired; k++) out[n++] = (struct ax_event){ AX_EV_MARK, handle_of(p), (int32_t)p->fired[k] }; p->nfired = 0; }
        if (b & AXE_NEED) out[n++] = (struct ax_event){ AX_EV_NEED, handle_of(p), p->enc ? (int32_t)(p->enc->csize - (p->enc->ctail - p->enc->chead))
                                                                                      : (int32_t)((p->nframes - (p->tail - p->head)) * p->bpf) };
        if (b & AXE_DRAINED) out[n++] = (struct ax_event){ AX_EV_DRAINED, handle_of(p), (b & AXE_EARLY) ? 1 : 0 };
    }
    return n;
}

// ---- suspend to disk: the voice table of one program --------------------
// Its rings and PCM are in its memory, which the image restores at the same
// addresses, so voices and sounds are saved as they are (same slots, so the
// handles stay valid) and come back held; the resume un-holds them.
int ax_snapshot(const void *owner, int (*put)(const void *, uint64_t))
{
    static struct voice vs[AX_OWNER_VOICES + AX_OWNER_STREAMS];
    static uint32_t vi[AX_OWNER_VOICES + AX_OWNER_STREAMS];
    uint32_t nv = 0;
    static struct sound ss[AX_OWNER_SOUNDS];
    static uint32_t si[AX_OWNER_SOUNDS];
    uint32_t ns = 0;
    struct group_values groups = { {65536,65536,65536,65536}, {65536,65536,65536,65536}, {0} };
    {
        AUDIO_LOCK;
        struct group_values *g = owner_groups(owner, 0);
        if (g) groups = *g;
        for (int i = AUDIO_KVOICES; i < AUDIO_VOICES && nv < sizeof vi / 4; i++)
            if (v[i].owner == owner && v[i].type != V_FREE) { vi[nv] = (uint32_t)i; vs[nv++] = v[i]; }
        for (int i = 0; i < AX_SOUNDS && ns < AX_OWNER_SOUNDS; i++)
            if (snd[i].owner == owner) { si[ns] = (uint32_t)i; ss[ns++] = snd[i]; }
    }
    uint32_t hdr[3] = { 0x58415635u, nv, ns };                     // v5: encoded PCM, queues and exact decoder state
    if (put(hdr, sizeof hdr) || put(&groups, sizeof groups)) return -1;
    for (uint32_t k = 0; k < nv; k++) {
        if (put(&vi[k], 4) || put(&vs[k], sizeof vs[k])) return -1;
        struct audio_echo *echo = echo_of(&vs[k]); uint32_t effect = echo ? PIN_AUDIO_EFFECT_ECHO : PIN_AUDIO_EFFECT_NONE;
        if (put(&effect, sizeof effect) || (echo && put(echo, sizeof *echo))) return -1;
        if (vs[k].enc) {
            struct aenc *a = malloc(sizeof *a);
            if (!a) return -1;
            *a = *vs[k].enc; a->dec = 0;
            int r = put(a, sizeof *a);
            free(a);
            if (r || enc_snapshot(vs[k].enc->dec, put)) return -1;
        }
    }
    for (uint32_t k = 0; k < ns; k++) {
        if (put(&si[k], 4) || put(&ss[k], sizeof ss[k])) return -1;
        if (ss[k].owned_bytes && put(ss[k].data, ss[k].owned_bytes)) return -1;
    }
    return 0;
}

int ax_restore(const void *owner, int (*get)(void *, uint64_t))
{
    uint32_t hdr[3];
    if (get(hdr, sizeof hdr) || hdr[0] < 0x58415631u || hdr[0] > 0x58415635u || hdr[1] > AX_OWNER_VOICES + AX_OWNER_STREAMS || hdr[2] > AX_OWNER_SOUNDS)
        return -1;
    if (hdr[0] >= 0x58415633u) {
        struct group_values groups;
        if (get(&groups, sizeof groups)) return -1;
        for (int i = 0; i < 4; i++) if (groups.volume[i] > 65536 || groups.duck[i] > 65536 || groups.paused[i] > 1) return -1;
        AUDIO_LOCK;
        struct group_values *g = owner_groups(owner, 1);
        if (!g) return -1;
        *g = groups;
    }
    int lost = 0;
    for (uint32_t k = 0; k < hdr[1]; k++) {
        uint32_t i;
        struct voice x;
        if (get(&i, 4) || get(&x, sizeof x)) return -1;
        struct audio_echo *echo = 0;
        if (hdr[0] >= 0x58415634u) {
            uint32_t effect;
            if (get(&effect, sizeof effect) || effect > PIN_AUDIO_EFFECT_ECHO) return -1;
            if (effect) {
                echo = malloc(sizeof *echo);
                if (!echo) return -1;
                if (get(echo, sizeof *echo) || !audio_echo_valid(echo)) { free(echo); return -1; }
            }
        }
        x.vflags &= ~AX_FX_MASK;                                     // pool slots change across a restore
        struct aenc *encoded = 0;
        if (x.enc) {
            if (hdr[0] < 0x58415635u) { free(echo); lost++; continue; }
            encoded = calloc(1, sizeof *encoded);
            if (!encoded) { free(echo); return -1; }
            if (get(encoded, sizeof *encoded) || encoded->dec || !encoded->cring ||
                encoded->csize < 16384 || encoded->csize > (64u << 20) || encoded->ctail < encoded->chead ||
                encoded->ctail - encoded->chead > encoded->csize || encoded->cend < 0 || encoded->cend > 1 ||
                encoded->ncm < 0 || encoded->ncm > 8 || (encoded->rate && (encoded->rate < 4000 || encoded->rate > 192000)) ||
                x.type != V_STREAM || x.fmt != AX_S16 || x.channels != 2 || x.bpf != 4 || x.nframes != ENC_PCM_FRAMES ||
                x.tail - x.head > ENC_PCM_FRAMES || x.npm < 0 || x.npm > 8 || x.nfired < 0 || x.nfired > 4) {
                free(encoded); free(echo); return -1;
            }
            for (int j = 0; j < encoded->ncm; j++) {
                // A decode step may pass an EVENT marker before the next
                // service iteration moves it to the PCM queue.
                if ((encoded->cm[j].kind == PIN_MARK_TRACK && encoded->cm[j].at < encoded->chead) || encoded->cm[j].at > encoded->ctail ||
                    (j && encoded->cm[j].at < encoded->cm[j-1].at) ||
                    (encoded->cm[j].kind != PIN_MARK_TRACK && encoded->cm[j].kind != PIN_MARK_EVENT)) {
                    free(encoded); free(echo); return -1;
                }
            }
            encoded->dec = enc_restore(get);
            if (!encoded->dec) { free(encoded); free(echo); return -1; }
            x.enc = encoded; x.src = (const uint8_t *)encoded->pcm;
        }
        AUDIO_LOCK;
        int encoded_count = 0;
        if (encoded) for (int j = AUDIO_KVOICES; j < AUDIO_VOICES; j++) if (v[j].enc && v[j].type == V_STREAM) encoded_count++;
        if (i < AUDIO_KVOICES || i >= AUDIO_VOICES || v[i].type != V_FREE || encoded_count >= ENC_STREAMS) {
            if (encoded) { enc_free(encoded->dec); free(encoded); }
            free(echo); lost++; continue;
        }
        x.owner = owner;
        x.flt = (struct ax_flt){ 0 }; x.flt_seen = 0; x.fown = 0;     // a restored program starts open
        if (echo_adopt(&x, echo)) { if (encoded) { enc_free(encoded->dec); free(encoded); } free(echo); return -1; }
        x.held = 1;
        x.evbits = 0;
        x.end_abs = 0; x.starved = 0;
        if (x.paced && x.type == V_STREAM) { x.priming = 1; x.prime_since = 0; }
        if (!encoded && x.state == AXS_PLAYING && x.type == V_STREAM && !x.paced && !x.ended) x.state = AXS_STARTING;   // borrowed PCM re-primes; encoded queue is restored intact
        v[i] = x;
    }
    for (uint32_t k = 0; k < hdr[2]; k++) {
        uint32_t i;
        struct sound x;
        if (get(&i, 4) || get(&x, sizeof x)) return -1;
        if (hdr[0] == 0x58415631u) x.owned_bytes = 0; // legacy trailing padding was not ownership
        if (x.owned_bytes) {
            if (x.owned_bytes > SOUND_FILE_PCM_MAX || (uint64_t)x.frames * x.bpf != x.owned_bytes) return -1;
            void *pcm = malloc(x.owned_bytes);
            if (!pcm) return -1;
            if (get(pcm, x.owned_bytes)) { free(pcm); return -1; }
            x.data = pcm;
        }
        AUDIO_LOCK;
        if (i >= AX_SOUNDS || snd[i].owner) { if (x.owned_bytes) free((void *)x.data); lost++; continue; }
        x.owner = owner;
        snd[i] = x;
    }
    {
        AUDIO_LOCK;
        for (int k = AUDIO_KVOICES; k < AUDIO_VOICES; k++) {
            struct voice *p = &v[k];
            if (p->owner != owner || p->type != V_SAMPLE || p->sound < 0) continue;
            if (p->sound >= AX_SOUNDS || snd[p->sound].owner != owner) { p->type = V_FREE; p->owner = 0; lost++; }
            else p->src = snd[p->sound].data; // owned file PCM has a new kernel address after resume
        }
    }
    return lost;
}
