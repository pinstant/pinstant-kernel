#ifndef AUDIO_H
#define AUDIO_H
// audio.c - the kernel's sound mixer: N voices (PCM streams and one-shot
// samples) at any rate, resampled (linear) to 48 kHz stereo, per-voice
// volume/pan, master volume and mute, written ahead into the HDMI audio ring
// (hdmi_audio.c). Polled: call audio_pump() often (every frame and while
// waiting); it tops the hardware ring up to AUDIO_LEAD_FRAMES ahead.
// GPL-2.0-or-later.

#include <stdint.h>

#define AUDIO_RATE        48000
#define AUDIO_KVOICES     16          // the kernel's own voices (streams, samples, tones, UI)
#define AX_VOICES         96          // programs' handle voices (sounds + streams), above those
#define AUDIO_VOICES      (AUDIO_KVOICES + AX_VOICES)
#define AX_SOUNDS         512         // programs' sounds, all together
#define AX_OWNER_VOICES   32          // per program
#define AX_OWNER_STREAMS  8
#define AX_OWNER_SOUNDS   256
#define AX_S16 1                      // = PIN_AUDIO_S16 / _F32 / _U8
#define AX_F32 2
#define AX_U8  3
#define AUDIO_STREAMS     4           // voices that are PCM queues (game / Quake / system)
#define AUDIO_STREAM_FRAMES 16384     // per-stream queue (frames, s16 stereo)
#ifndef AUDIO_LEAD_FRAMES
#define AUDIO_LEAD_FRAMES 4800        // 100 ms written ahead of the DMA (pump gaps of 50 ms seen on the Pi)
#endif
#ifndef AUDIO_STREAM_AHEAD_FRAMES
#define AUDIO_STREAM_AHEAD_FRAMES 768 // 16 ms: how far ahead streams are mixed with the timer refill
#endif
#ifndef AUDIO_LEAD_IRQ_FRAMES
#define AUDIO_LEAD_IRQ_FRAMES 1536    // 32 ms while the 2 ms timer refill runs (audio_timer_start)
#endif
#define AUDIO_VOL_MAX     256         // unity gain

int  audio_init(void);                // 0 = hardware up; mixer works either way
int  audio_hw_ok(void);
void audio_pump(void);                // top the hardware ring up (cheap; call often)
void audio_set_master(int vol);       // 0..256
int  audio_master(void);
void audio_mute(int on);              // overlay open / pause (ramps, no click)
int  audio_muted(void);
void audio_silence(void);             // drop everything already in the ring (before a long stall)

// PCM streams: a queue the owner keeps fed (games, Quake). Formats: s16
// interleaved, 1 or 2 channels, any rate 8000..96000 (resampled).
int  audio_stream_open(uint32_t rate, uint32_t channels);      // -> id >= 0, < 0 error
int  audio_stream_write(int id, const int16_t *frames, uint32_t count);  // -> frames queued
int  audio_stream_queued(int id);                               // frames not yet mixed (at its rate)
int  audio_stream_space(int id);
void audio_stream_close(int id);
void audio_stream_clear(int id);
// Apps' streams (audio_open): jitter buffer, drift following and per-app
// stats in the audio summary. cap = the app's queue limit (0 = none).
void audio_stream_set_paced(int id, uint32_t cap, const char *name);
// The program whose owner filter (below) applies to this kernel stream.
void audio_stream_set_filter_owner(int id, const void *owner);
// Explicit developer capture: at most ten seconds of accepted legacy PCM
// input and played mixer output in memory. No filesystem work in the mixer.
struct audio_capture_info {
    uint32_t active, voice, input_rate, input_channels;
    uint32_t input_bytes, output_bytes, input_cap, output_cap;
    uint32_t lost_output_frames;
    uint64_t offered_frames, accepted_frames;
    uint32_t short_writes, partial_fills, joins, late_gaps;
    char name[24];
};
int audio_capture_start(int voice, uint32_t seconds); // voice=-1: first paced stream
void audio_capture_stop(void);                     // retains data until next start
void audio_capture_info(struct audio_capture_info *out);
long audio_capture_read(int input, uint32_t offset, void *out, uint32_t bytes);
void audio_set_volume(int voice, int vol, int pan);             // vol 0..256, pan -128..127

// One-shot / looping samples the caller keeps alive while playing.
int  audio_play(const int16_t *data, uint32_t frames, uint32_t rate, uint32_t channels,
                int vol, int pan, int loop);                    // -> voice id or < 0
// Kernel one-shot with the same low-latency injection used by UI sounds.
int audio_play_now(const int16_t *data, uint32_t frames, uint32_t rate, uint32_t channels, int vol, int pan);
// Pointer identity protects a finished/reused kernel voice slot from stale stops.
int audio_sample_playing(int voice, const int16_t *expected);
void audio_stop_sample(int voice, const int16_t *expected);      // fade future mixing over5ms
void audio_stop(int voice);
int  audio_playing(int voice);

// Test tone (generated, sine): hz, ms, vol 0..256. -> voice id.
int  audio_tone(uint32_t hz, uint32_t ms, int vol);
int  audio_tone_at(uint32_t hz, uint32_t ms, int vol, uint32_t delay_ms);
void audio_chime(void);               // boot chime (UISND_BOOT)

// UI sounds (uisnd.h UISND_*): played at once (mixed into the ring already
// written ahead, ~2 ms latency), at most 3 at a time. vol 0..256.
int  audio_ui_sound(int id, int vol);

// Host tests: mix n frames into out (no hardware).
void audio_mix(int16_t *out, uint32_t n);
extern uint32_t audio_lead;            // frames written ahead now (one of the two above)
extern uint32_t audio_stream_ahead;    // streams: mixed this far ahead (0 = up to audio_lead)

// Timer refill (bgsched.c owns the GIC): audio_timer_start once the GIC is up
// (enables IRQs on core 0 for good; 0 = running); audio_timer_irq from the
// IRQ handler for PPI 27 (the EL1 virtual timer).
int  audio_timer_start(void);
void audio_timer_irq(void);

// Period interrupt (audio v2 step 1, docs/audio-api.md section 1): the DMA's
// channel interrupt after every 4 ms period replaces the timer. bgsched.c
// enables the GIC line, calls audio_dma_irq_start, and keeps it only if
// periods arrive (audio_dma_irq_count); otherwise audio_dma_irq_stop and the
// timer as before.
int      audio_dma_irq_start(void);   // 0 = INTEN set, IRQs on
void     audio_dma_irq_stop(void);
void     audio_dma_irq(void);         // from the IRQ handler for hdmi_audio_dma_irq_id()
uint32_t audio_dma_irq_count(void);

// ---- programs' sounds, voices and streams (agent H, docs/audio-streams.md;
// the ABI's audio_sound_* / audio_play / audio_stream_* / audio_voice_*,
// rc11). `owner` is the program; memory (PCM, rings) is the caller's and
// must stay until audio_sound_free / ax_voice_destroy / ax_owner_gone.
// Handles: >= 0 (a generation in bits 16..30), PIN_E_* < 0.
#include "pin_abi.h"
int     ax_sound_load(const void *owner, const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f);
int     ax_sound_load_file_memory(const void *owner, const void *file, uint32_t bytes);
uint64_t ax_owner_bytes(const void *owner); // owned file PCM and effect buffers; no separate owner quota
int     ax_group_set(const void *owner, uint32_t group, uint32_t op, int32_t value, uint32_t ramp_ms);
int     ax_sound_free(const void *owner, int s);
int     ax_play(const void *owner, int s, const struct pin_voice_cfg *c);
int     ax_stream_create(const void *owner, const struct pin_stream_cfg *c);
int64_t ax_stream_write(const void *owner, int v, const void *data, uint32_t bytes);   // -> bytes copied
int64_t ax_stream_queued(const void *owner, int v);                                    // bytes not mixed yet
int     ax_stream_end(const void *owner, int v);
int     ax_stream_flush(const void *owner, int v);
int     ax_owner_playing(const void *owner);   // a voice of owner plays (bgsched.c, media session)
// The OS volume of one program (volume keys, volkeys.c): gain 0..65536 on
// everything it plays, its voices and the kernel streams it feeds, ramped
// over ramp_ms. The program is not told. Unity again at ax_owner_gone.
int     ax_owner_volume(const void *owner, uint32_t gain, uint32_t ramp_ms);   // 0, PIN_E_INVAL, PIN_E_NOMEM
// Programs with a media session share a mixer gain across all voices,
// streams and tracks. Attach on publication, detach on end or teardown.
void ax_media_volume(uint32_t gain);
void ax_media_owner(const void *owner, int enabled);
uint32_t ax_owner_volume_get(const void *owner);
int     ax_owner_streaming(const void *owner);  // a stream with sound to put out, or a looping sound (not one-shots)
int     ax_stream_mark(const void *owner, int v, uint32_t kind, uint32_t id);   // PIN_MARK_* at what is written so far
int     ax_stream_play_buffer(const void *owner, const void *data, uint32_t bytes, const struct pin_audio_fmt *f,
                              const struct pin_voice_cfg *c);
int     ax_voice_ctl(const void *owner, int v, uint32_t op, int32_t value, uint32_t ramp_ms);
int     ax_voice_state(const void *owner, int v, struct pin_voice_state *out);
int     ax_voice_destroy(const void *owner, int v);
void    ax_owner_gone(const void *owner);                 // exit / teardown: everything of it, now
void    ax_owner_hold(const void *owner, int on);         // suspend / pause: its voices not mixed (state kept)
// ---- the owner filter (docs/audio-filter.md; live-dash DESIGN.md 3.1 B) ----
// A low-pass with a gain on everything one program plays, for the kernel and
// the shell to set: the program is not told and cannot tell. OPEN is today's
// mixer, bit for bit. MUFFLED is "outside the club": 4-pole low-pass at about
// 300 Hz, -6 dB. CLOSED sweeps down to 40 Hz and to silence; the program's
// streams are still consumed at their normal speed, so it neither blocks nor
// drifts. Kernel sounds (UI sounds, the boot cue, tones) and other programs
// are never touched.
#define AX_HAS_OWNER_FILTER 1
#define AX_FILTER_OPEN    0        /* same values as PIN_LIVE_AUDIO_* */
#define AX_FILTER_MUFFLED 1
#define AX_FILTER_CLOSED  2
#define AX_FILTER_DEF_HZ        300       // the MUFFLED target unless tuned (os_settings: audio_muffle)
#define AX_FILTER_DEF_GAIN_Q12  2053      // -6 dB
#define AX_FILTER_DEF_RAMP_MS   300
#define AX_FILTER_MIN_HZ        60
#define AX_FILTER_MAX_HZ        8000
// Ramp every voice of `owner` (a struct prog *) to the target over ramp_ms
// (0 = the default ramp; never shorter than 5 ms; at most 60000). A ramp
// under way is bent from where it is: no jump. Voices the program starts
// later begin at its position. An exempt owner (ax_owner_filter_exempt, or
// one with a media session: audio_filter_ctl.c) is only ever opened: 0 and
// nothing happens. 0, PIN_E_INVAL, PIN_E_NOMEM. Any core.
int  ax_owner_filter(const void *owner, uint32_t mode, uint32_t ramp_ms);
// MUFFLED for a program that is stopped at a pause point (the mini-dash):
// what plays on without it (sounds, loops, encoded music) is muffled; a PCM
// stream it feeds is swept shut inside the audio it still has queued, so it
// does not run out with a click half way down. Undo with ax_owner_filter(OPEN).
int  ax_owner_filter_paused(const void *owner, uint32_t ramp_ms);
int  ax_owner_filter_mode(const void *owner);                    // AX_FILTER_* it is set to
int  ax_owner_filter_exempt(const void *owner, int on);          // media / music programs: never muffled or shut
// Tunables: cutoff (Hz) and gain (Q12, 4096 = unity) of the MUFFLED target;
// 0 keeps a value. Programs muffled now follow over 100 ms (tune by ear).
void ax_filter_tune(uint32_t muffled_hz, uint32_t muffled_gain_q12);
void ax_filter_set_ramp(uint32_t ramp_ms);                       // the default ramp
struct ax_filter_info {
    uint32_t muffled_hz, muffled_gain_q12, ramp_ms;
    uint32_t owners_muffled, owners_closed, owners_exempt;
    uint32_t voices_filtering, voices_closed;                    // now
    uint64_t frames, calls, mix_us;                              // since boot: voice-frames mixed through a filter, mixer calls, their whole time
};
void ax_filter_info(struct ax_filter_info *out);
uint32_t ax_filter_bench(uint32_t frames);                       // the filter alone here: ns per stereo frame x 100
// audio_filter_ctl.c: the mini-dash opened over p (live: p keeps running
// under it) / closed again. Muffles a game instead of muting everything when
// the setting is on; otherwise exactly the old audio_mute(1) / audio_mute(0).
struct prog;
void audio_overlay_pause(struct prog *p, int live);
void audio_overlay_resume(struct prog *p);
// Events the mixer flagged since the last call (the program's own core
// pushes them as PIN_EV_AUDIO_NEED / _DRAINED): -> count.
enum { AX_EV_NEED = 1, AX_EV_DRAINED = 2, AX_EV_MARK = 3 };
struct ax_event { int type, voice; int32_t value; };
int     ax_take_events(const void *owner, struct ax_event *out, int max);
// Suspend to disk (abi.c's snapshot): the program's voices and sounds as
// they are; restored into the same slots, held until it resumes. Restore
// -> how many could not come back (their slots were taken), < 0 = damaged.
int     ax_snapshot(const void *owner, int (*put)(const void *, uint64_t));
int     ax_restore(const void *owner, int (*get)(void *, uint64_t));

#endif
