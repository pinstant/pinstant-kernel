# Audio streams: the OS mixer, handles, and "ask me for more"

Design (⬜H, 2026-12-06). **Approved by the user 2026-12-06** (decisions at the end); being implemented. GPL-2.0 (this project). The ABI parts are
proposals for 🟧E, who assigns the numbers.

This doc merges the user's model into `docs/audio-api.md` and replaces that doc's sections 2–4
(voice mixer, pull streams, push compatibility). The DMA period interrupt (its section 1) is done.
The music stream (its section 5) stays, and becomes one kind of stream here.

## What the user asked for

> the os owns audio. it runs a mixer constantly, apps and the OS can request a new "stream" -
> the mixer takes all of the streams, mixes them and plays them. if there no streams, the mixer
> just produces a buffer of silence. streams are a set size (requested by the user) but ring. as
> the mixer pulls data off a stream, its "freed" for writing too. if an app tries to write
> enough to the stream that would cause it to write over unread bytes, the write method returns
> how many bytes were actually copied to the stream. for sound effects and music, the caller can
> just ask for a buffer the size of the sound effect and submit the entire buffer ahead of
> schedule. when a stream is set up, the caller is given a handle which it can use for
> pause/resume/stop and volume controls (and maybe simple effects like echo in the future). if
> the buffer looks like its going to run out of data, it should fire an event to the caller,
> asking for more audio data. if data runs out, the audio is stopped cleanly. it might be worth
> looking at how monogame does audio, its a good system.

**Short answer:** the kernel already has the first half: a mixer that always runs, driven by the
hardware, silent when idle. Apps get only one small queue, with no handle, no events and no
clean stop. This design gives every app many **streams**, each with a **handle**, a ring of the
size it asks for, a **low-water event**, and a **drained** state. A stream holding a whole sound
plays exactly like MonoGame's `SoundEffectInstance`; a ring fed on request plays like its
`DynamicSoundEffectInstance`.

## 1. Gap analysis

### What matches already (main, a859a1e)

| The user's model | Today |
|---|---|
| The OS owns audio; the mixer runs constantly | `audio.c`. The DMA's "period done" interrupt (every 4 ms, audio v2 step 1, 1c623ca) drives the mix; on the Pi, 4,999 interrupts per 20 s at 0.01 % CPU. With 🟥F's SMP step 3 (4a68635) the mixer runs on core 0 when `USE_SMP=2`. |
| No streams means silence | The ring's "clear" control blocks play zeros. Nothing is mixed when nothing plays. |
| Apps and the OS open streams | The kernel has 4 stream voices and 12 one-shot sample voices. The OS uses them for UI sounds (`uisnd`), the chime and Quake-in-kernel. |
| Write returns what was taken | `audio_write` returns the frames taken (0 = full). |
| A ring of a requested size | `audio_open`'s `buffer_frames` (256..16384) caps the queue. |

### What differs

| The user's model | Today | Gap |
|---|---|---|
| Many streams per app | **One** push stream per app (`audio_open`), and only 2 apps at once | Need N handles per app |
| A sound effect submitted as one whole buffer | Queue capped at 16,384 frames (0.34 s at 48 kHz). One queue, so effects must be mixed by the app. The kernel's `audio_play` (one-shot) isn't in the ABI. | Need whole-buffer streams, played many times |
| A handle with pause / resume / stop / volume | No handle. Close only. Volume is the system's alone. | Missing |
| Effects later (echo) | None | Hook needed |
| "Fire an event … asking for more" | None. Apps poll `audio_queued()` every frame. (`audio-api.md` proposed `PIN_EV_AUDIO_NEED` for pull streams; not built.) | Missing |
| "If data runs out … stopped cleanly" | An underrun is silence and the stream waits. Since 8d13840 an app's stream re-primes (stays silent until about 2 writes plus a cushion are queued). There's no "drained" state, no event, and no fade, so a hard stop mid-waveform can click. | Missing |
| Bytes | Frames | Cosmetic: the new API counts bytes, as the user and MonoGame do, with frame helpers |

### Why most games are choppy and Quake isn't

Yes: it's **small blocks pushed just in time**.

- **Quake** paints `_snd_mixahead` (0.1 s) ahead of its play position on every frame. Its queue
  never falls below ~80 ms, so a late frame or a 59.94-vs-60 drift never empties it.
- **The emulators**, including the Mega Drive one that runs Kid Chameleon, push **one video
  frame of sound per frame**: 800 frames at 48 kHz, about 16.7 ms. That's barely more than the
  kernel's 16 ms stream look-ahead. So:
  - every late frame (a 2–6 ms write jitter, a missed vsync) runs the queue dry;
  - before 8d13840 the stream then restarted 2 ms after the DMA with no cushion, and broke up
    again at the next jitter;
  - the 0.1 % rate mismatch (59.94 Hz display against a 48 kHz clock) drains a frame's worth
    every ~16 s on top.
  - The Pi's log showed exactly this: `sgap 180 join 3147`. The host model reproduces it (990
    glitches in 50 s).
- **8d13840 (on main)** puts a jitter buffer under every app stream. A stream doesn't start
  until two writes plus a cushion are queued, re-primes on a gap, and follows the drift by up to
  0.3 %. On the host that takes the same pusher from 990 glitches to 0.
  - It helps every old package without changes, but **the user hasn't heard it yet** (the
    games test is still pending).
- **How this model fixes the cause rather than the symptom:**
  1. The app picks the **ring size**, and the stream starts only once a **start level** is
     queued. Nobody is stuck with a 16 ms cushion.
  2. The kernel **asks** for data with `PIN_EV_AUDIO_NEED` when the ring falls below the app's
     **low-water mark**, measured in time. "Push one frame's worth each frame" becomes "keep 50
     ms queued; I'll tell you when it's 30". A late frame now eats into 30 ms of margin instead
     of 0.
  3. **Sound effects and music never stream at all:** a whole effect is one buffer submitted
     ahead. Only true streams (emulator output, decoded music, voice chat) use rings.
  4. A run-out is a **clean, signalled stop** (a short fade plus `PIN_EV_AUDIO_DRAINED`), not a
     glitch. Streams that must survive a hiccup, such as emulators and the old API, can ask to
     **resume** instead (`PIN_STREAM_RESUME`, below).

## 2. The model and the API

### Two objects, mapped to MonoGame

| Ours | MonoGame | What it is |
|---|---|---|
| **sound** (`pin_sound_t`) | `SoundEffect` | Immutable PCM in the app's memory (libpin copies it there), registered once. Played by any number of voices. Freed by the app or at exit. |
| **voice** from a sound (`audio_play`) | `SoundEffectInstance` | Plays a sound: play, pause, resume, stop, volume, pan, pitch, loop. Ends by itself (state STOPPED, `PIN_EV_AUDIO_DRAINED` if asked for). |
| **stream** voice (`audio_stream_create`) | `DynamicSoundEffectInstance` | A ring of the size asked for. `audio_stream_write` returns the bytes copied. `PIN_EV_AUDIO_NEED` is `BufferNeeded`, and queued bytes is `PendingBufferCount`. Same controls as any voice. |

- Both voice kinds share one **handle** type and one set of controls.
- "Ask for a buffer the size of the sound effect and submit the entire buffer ahead of schedule"
  works both ways:
  - **as a sound:** load it once, play it many times;
  - **as a stream:** create one sized to the effect, write all of it, play. That is the user's
    exact words and suits generated audio. The convenience `audio_stream_play_buffer` does it in
    one call.

### Calls

All calls go through the ABI table (rc11, entries 127..140; 🟧E assigned the numbers): they never
block, and return `PIN_E_*` on error. As built (console `src/kernel/pin_abi.h`; the SDK copy is
🟧E's):

```c
/* rc11 (agent H, docs/audio-streams.md): entries 127..140, the OS mixer's
 * sounds, voices and streams (MonoGame-style; audio.c). Audio memory is
 * yours: rings and sounds live in your program's memory (they count against
 * it and are part of a suspend image); the kernel reads them while they
 * play. Keep them alive and unchanged until audio_voice_destroy /
 * audio_sound_free (or exit). PIN_E_INVAL if a pointer is outside the
 * program, or for a stale handle.
 *   127 pin_sound_t audio_sound_load(const void *pcm, uint32_t bytes, const struct pin_audio_fmt *f)
 *   128 pin_sound_t audio_sound_load_file(const char *path, uint32_t flags)   PIN_E_NOTSUP for now
 *   129 int         audio_sound_free(pin_sound_t s)             its voices stop
 *   130 pin_voice_t audio_play(pin_sound_t s, const struct pin_voice_cfg *c)   NULL c = defaults
 *   131 pin_voice_t audio_stream_create(const struct pin_stream_cfg *c)
 *   132 int64_t     audio_stream_write(pin_voice_t v, const void *data, uint32_t bytes)  -> bytes copied
 *   133 int64_t     audio_stream_queued(pin_voice_t v)          bytes not yet mixed
 *   134 int         audio_stream_end(pin_voice_t v)             play out what is queued, then DRAINED
 *   135 int         audio_stream_flush(pin_voice_t v)           drop what is queued
 *   136 pin_voice_t audio_stream_play_buffer(const void *data, uint32_t bytes,
 *                       const struct pin_audio_fmt *f, const struct pin_voice_cfg *c)  data = the ring
 *   137 int         audio_voice_ctl(pin_voice_t v, uint32_t op, int32_t value, uint32_t ramp_ms)
 *   138 int         audio_voice_state(pin_voice_t v, struct pin_voice_state *out)
 *   139 int         audio_voice_destroy(pin_voice_t v)
 *   140 int         audio_stream_mark(pin_voice_t v, uint32_t kind, uint32_t id)   reserved (PIN_E_NOTSUP) */
typedef int32_t pin_sound_t;
typedef int32_t pin_voice_t;
#define PIN_AUDIO_F32 2           /* interleaved float, -1..1 */
#define PIN_AUDIO_U8  3           /* interleaved unsigned 8-bit (128 = 0) */
struct pin_audio_fmt {
    uint32_t rate;                /* 4000..192000 Hz (resampled to 48 kHz) */
    uint16_t channels;            /* 1 or 2 */
    uint16_t format;              /* PIN_AUDIO_S16 / _F32 / _U8 */
    uint32_t _pad[2];
};
#define PIN_VOICE_PAUSED    (1u << 0)     /* create without starting (audio_voice_ctl PLAY) */
#define PIN_VOICE_LOOP      (1u << 1)     /* sounds: loop loop_start..loop_end */
#define PIN_VOICE_HQ        (1u << 2)     /* better resampling (accepted; linear for now) */
#define PIN_VOICE_EVENTS    (1u << 3)     /* sounds: PIN_EV_AUDIO_DRAINED when it ends */
#define PIN_VOICE_GROUP_SHIFT 8           /* bits 8..9: */
#define PIN_VOICE_GROUP_SFX   (0u << 8)
#define PIN_VOICE_GROUP_MUSIC (1u << 8)
#define PIN_VOICE_GROUP_VOICE (2u << 8)
#define PIN_VOICE_GROUP_UI    (3u << 8)
#define PIN_STREAM_RESUME   (1u << 20)    /* on run-out: wait silent and re-prime to start_ms (no stop) */
#define PIN_STREAM_FOLLOW   (1u << 21)    /* speed follows the fill level by up to 0.3 % (producers paced by video) */
struct pin_voice_cfg {            /* all-zero = defaults */
    uint32_t size;                /* sizeof(struct pin_voice_cfg) */
    uint32_t flags;               /* PIN_VOICE_* */
    int32_t  volume;              /* 1..65536 = up to 1.0; 0 = 1.0 */
    int32_t  pan;                 /* -32768 (left) .. 32767 (right) */
    uint32_t pitch;               /* 16.16 rate factor, 0 = 1.0 (0.25 .. 4.0) */
    uint32_t loop_start, loop_end;    /* frames; loop_end 0 = the whole sound */
    uint32_t fade_in_ms;
    uint32_t effect;              /* 0 = none (effects later: echo) */
    uint32_t _pad[3];
};
struct pin_stream_cfg {
    uint32_t size;                /* sizeof(struct pin_stream_cfg) */
    struct pin_audio_fmt fmt;
    uint32_t ring_bytes;          /* the ring's size (whole frames used), 1 KB .. 64 MB */
    uint32_t low_water_ms;        /* PIN_EV_AUDIO_NEED when queued audio falls below this (0 = never) */
    uint32_t start_ms;            /* starts playing once this much is queued (0 = low_water_ms) */
    uint32_t flags;               /* PIN_STREAM_* and PIN_VOICE_PAUSED */
    uint32_t _pad0;
    uint64_t ring;                /* your memory, ring_bytes long, 16-byte aligned */
    struct pin_voice_cfg voice;   /* volume / pan / pitch / group */
};
#define PIN_VSTATE_STOPPED  0
#define PIN_VSTATE_STARTING 1     /* a stream filling up to start_ms */
#define PIN_VSTATE_PLAYING  2
#define PIN_VSTATE_PAUSED   3
#define PIN_VSTATE_DRAINED  4     /* a stream that ran out or was ended and played out */
struct pin_voice_state {
    uint32_t state;               /* PIN_VSTATE_* */
    uint32_t queued_bytes;
    uint64_t frames_played;       /* source frames mixed */
    uint32_t underruns;           /* run-outs (streams) */
    uint32_t low_water_ms;
    uint32_t _pad[2];
};
#define PIN_VOICE_OP_PLAY   1     /* start / restart (a stopped or drained stream: from what is queued) */
#define PIN_VOICE_OP_PAUSE  2
#define PIN_VOICE_OP_RESUME 3
#define PIN_VOICE_OP_STOP   4     /* fade; a sound's voice ends, a stream drops its queue */
#define PIN_VOICE_OP_VOLUME 5     /* value 0..65536 */
#define PIN_VOICE_OP_PAN    6     /* value -32768..32767 */
#define PIN_VOICE_OP_PITCH  7     /* value 16.16 */
#define PIN_VOICE_OP_LOOP   8     /* value 0 / 1 */
#define PIN_VOICE_OP_EFFECT_PARAM 9   /* later */
_Static_assert(sizeof(struct pin_audio_fmt) == 16 && sizeof(struct pin_voice_cfg) == 48 &&
               sizeof(struct pin_stream_cfg) == 96 && sizeof(struct pin_voice_state) == 32, "rc11 audio structs");
```

### Events

They come through the existing `event_poll` queue (`struct pin_event`, `code` = the voice
handle's low 16 bits, `value2` = the full handle):

| Event | When | `value` |
|---|---|---|
| `PIN_EV_AUDIO_NEED` | queued audio fell below `low_water_ms`. Edge-triggered: it re-arms once the level is back above. It is also sent at once if a stream is played below its low-water mark. | free bytes in the ring now |
| `PIN_EV_AUDIO_DRAINED` | a stream ran out (without `RESUME`), was ended with `audio_stream_end` and played out, or a sound voice with `_EVENTS` finished. The voice is STOPPED or DRAINED, faded over the last 2 ms (the mixer knows the end is coming, since it mixes ahead). | 0 = played out, 1 = ran dry early |

- **Why events at all, rather than callbacks:** app code never runs in the interrupt or on
  core 0. Events are handled at the app's next pause point (`event_poll`, `wait_vsync`). So a
  low-water mark must cover one frame plus a margin.
- **SDK guidance:**
  - per-frame games: `low_water_ms` ≥ 35 and `ring` ≥ 70 ms;
  - music: 250 ms / 1 s;
  - emulators: 40 / 100 ms with `FOLLOW | RESUME`.
- `audio-api.md`'s **audio jobs** (an SMP worker core runs the app's fill function the moment
  NEED fires) stay as the later step for apps that want ~10 ms latency.
- **SMP:** the mixer (core 0) only sets per-voice flag bits with an atomic OR. The app's own
  core turns them into events in `pump()` at its pause points, the same pattern as
  `chore_status`. No event queue is touched from core 0 or from the interrupt.

### The mixer side

- **Rings and sounds live in the app's own memory** (the user: no separate cap). The app passes
  the ring (`pin_stream_cfg.ring`) and keeps PCM alive until `audio_sound_free`; libpin's wrappers
  malloc them. The kernel checks they lie inside the program and only references them. So they
  count against the app's memory, go with it, and are in its suspend image.
- **Writes:** `audio_stream_write` is a copy into the ring plus a release-store of the write
  index. The mixer on core 0 acquire-loads it: single producer, single consumer, so there is no
  lock on the data path.
- **Controls** (`audio_voice_ctl`) set the voice's targets under the audio lock (the same lock the
  mixer takes, `AUDIO_LOCK`: short, never across a copy). Sounds are mixed with the lead (32 ms),
  streams 16 ms ahead, so a control is heard within that. Ramps are applied in the mixer.
- **Resampling** is per voice, from any rate to 48 kHz:
  - linear by default, as now, at ~1 µs per 192-frame period per voice;
  - `HQ` 4-tap cubic at about twice the cost;
  - pitch is the same step, scaled.
  - speexdsp's resampler is BSD and in our libs. It is better than cubic, but ~10× the cost per
    voice, so it is for apps that resample their own audio at 48 kHz, not for the mixer.
- **Formats** (s16, f32, u8; mono or stereo) are converted in the mixer's per-voice fetch, which
  mixes in int32 with a soft limiter on the master bus.
- **Groups** (SFX, MUSIC, VOICE, UI) have their own volume, pause and duck, as in
  `audio-api.md`. The mini-dash ducks the game's groups instead of muting everything.
- **Effects hook:**
  - `effect` is a slot in each voice's chain (one per voice in v1), and later per group;
  - the first effect is echo: a delay line in the voice's allocation, plus feedback and mix;
  - effects run in the mixer on core 0 on 192-frame blocks, so they must be cheap and bounded.

### Limits

| | Per app | System |
|---|---|---|
| Voices (sound + stream) | 32 | 96 mixed at once. Past that, the quietest, lowest-priority sound voice is stolen; streams are never stolen. |
| Streams | 8 | 24 |
| Sounds | 256 handles | memory-bound |
| Ring + sound memory | only the app's overall memory budget (no separate audio cap) | |

### Suspend, resume, exit

- **Overlay / pause (`PIN_EV_PAUSED`):** every voice of the app ramps to silence in 5 ms and
  holds its position, then resumes on `RESUMED`. No data is lost (as today, but per voice).
- **Suspend to RAM:**
  - the voices are paused (as above) and the rings stay in RAM with the app;
  - on resume, play continues from the exact frame;
  - NEED fires at once if a stream is below its mark.
- **Suspend to disk:**
  - sounds and rings are in the app's region, so they are in the image;
  - on restore the kernel recreates the voice table from the recorded handles and state, and
    the rings' contents play on;
  - a stream that was RESUME-style re-primes first;
  - this replaces today's "re-open, the queue is dropped" (`suspend-design.md`).
- **Exit, crash, force-close:** every voice fades in 5 ms and the app's region goes with it.
  There are no stuck voices, because the kernel owns the voice table.

## 3. Compatibility

| Who | Today | With this model |
|---|---|---|
| **Old ABI:** `audio_open` / `write` / `queued` / `close` | one push stream | A **shim** over one stream voice: `ring = buffer_frames`, flags `RESUME \| FOLLOW`, `start_ms`/`low_water_ms` from 8d13840's pacing (two writes + a cushion), no events. Behaviour is unchanged for every existing package; the shim is the code on main today. |
| Quake (`snd_pin.c`, kernel `snd_pi.c`) | old ABI, ~100 ms queued | Unchanged. Optionally a stream with `low_water_ms` 60 and its `SNDDMA_Submit` on NEED. |
| Emulators (Game Boy, Atari 2600, Doom, the Mega Drive one) | old ABI, a frame per frame | Unchanged (the shim's jitter buffer). Recommended: a stream with `FOLLOW \| RESUME`, ring 100 ms, low-water 40 ms. The ports can drop their own rate-trim code. |
| MoonStream | old ABI at 48 kHz, 2400-frame queue | Unchanged. Later: a stream, ring 100 ms, writing Opus output on NEED. |
| libpinshell UI sounds | mixes its own stream, `TARGET` 1600 | Sounds loaded once, plus `audio_play(group UI)`. About 6 ms latency, and its mixer and `TARGET` code are deleted. |
| SDL2-style ports | n/a | `SDL_QueueAudio` maps to `audio_stream_write`. The callback model (`SDL_AudioCallback`) maps to libpin's `pin_audio_callback(v, fn)`, which calls `fn` from the app's event loop on NEED, for as many bytes as are free. |

- **ABI:**
  - the table is at 123 entries (rc9); the kernel uses 123..126 for AAC (🟧E's rc10);
  - this needs about **15 entries** (the calls above) and **2 events**, all appended;
  - **🟧E assigns the numbers.** My proposal: one contiguous rc11 block, `PIN_EV_AUDIO_NEED` =
    51, `PIN_EV_AUDIO_DRAINED` = 52 (after `JOB_DONE` 50), and `PIN_E_MUSIC_OWNED` stays −25;
  - the old four entries stay forever, as the shim.

## 4. Reference client: a DLNA music streamer (microapp)

The user wants a microapp that streams music from a DLNA/UPnP server.

- **Network:** the microapp browses (SSDP/UPnP ContentDirectory) and fetches the track over
  HTTP with its existing net calls.
- **Decoding** is too heavy for a microapp tick (2 ms every 10 frames), so it pushes **encoded**
  bytes and the kernel decodes. That's `audio-api.md` section 5, now as a stream kind:
  `pin_stream_cfg.fmt.format = PIN_AUDIO_ENC_MP3 / _FLAC / _AAC / _OPUS / _VORBIS`, with
  `ring_bytes` sized for ~15 s of compressed audio.
- **Decoders on core 0:**

  | Codec | Library | Licence |
  |---|---|---|
  | MP3 | minimp3 | CC0 |
  | FLAC | dr_flac | public domain / MIT-0 |
  | AAC | faad2 | GPL-2.0+, already in the kernel at ext 123..126 |
  | Opus | libopus | BSD-3, in our libs (not built yet: see Implementation status) |
  | Vorbis | stb_vorbis | public domain / MIT |

  - Decoded PCM goes into the voice's own 1 s PCM buffer, which rides out stalls.
- **Gapless track changes:**
  - `audio_stream_write` takes a **track boundary marker**
    (`audio_stream_mark(v, PIN_MARK_TRACK, id)`): the app appends the next track's bytes behind
    it as soon as the current one is fully fetched;
  - the decoder resets at the marker, with no silence inserted, and honours the encoder delay
    and padding (LAME/iTunes gapless info, FLAC is exact);
  - the app gets **`PIN_EV_AUDIO_MARK`** (value = id) when the marker is *played*, so its
    now-playing display changes on time. This is the one extra event this client needs.
- **Seek:**
  - `audio_stream_flush(v)` (ramp to silence, drop ring and decoder state), then write from the
    new byte offset (HTTP Range);
  - FLAC/MP3 sync on the next frame; the voice re-primes to `start_ms`.
- **Pause, resume, volume:** `audio_voice_ctl` on the handle, plus the MUSIC group volume and
  media keys (`PIN_EV_MEDIA`).
- **Background audio: yes, the model supports it.**
  - A microapp's resident instance owns its voices, so they live in the background slot, not
    in a game. They keep playing in the dashboard, the mini-dash and games.
  - Only the user can stop them. They end only when the microapp is closed, parked or
    uninstalled.
  - Only one background music owner at a time (`PIN_E_MUSIC_OWNED`, `PIN_EV_MUSIC_CHANGED`,
    `audio-api.md` 5a), so games can yield their own soundtrack.
  - The microapp's 2 ms tick only moves network bytes. With a 15 s ring, a tick every ~167 ms
    is far more than enough.

## Implementation status (⬜H)

- **Stage 1 (kernel core) and the kernel half of stage 2 (ABI) are built**, host-tested, not yet
  on the Pi:
  - `audio.c`: 96 handle voices above the kernel's 16, 512 sounds; s16 / f32 / u8, mono or
    stereo, any rate, pitch; per-voice gain ramps (volume, pan, pause, stop, fade-in); loops with
    loop points; streams with start level, low-water NEED, a 2 ms reserve that becomes the fade-out
    when a stream ends or runs dry (DRAINED 0 / 1), flush (re-primes), RESUME / FOLLOW on the
    jitter buffer of 8d13840; voice stealing past the limits; hold (suspend); owner teardown;
  - the old `audio_open` path is unchanged (it is the RESUME | FOLLOW case, on its own 4 kernel
    stream voices), so every existing package behaves exactly as before;
  - `abi.c`: entries 127..140, pointer checks, PIN_EV_AUDIO_NEED / _DRAINED at pause points,
    teardown; `loader.c`: a frozen program's voices are held; a suspend image carries its
    voices and sounds (same slots, so the handles stay valid; streams re-prime on the resume);
  - a voice that goes at once (destroy, exit, stolen, its sound freed) while audible plays its
    next 5 ms from a kernel-owned copy, faded to 0, where its audio ends in the ring (8 tails;
    past that it cuts): no click, and the program may free its ring / PCM straight away;
  - `test/audio/streams_test.c`: the synthetic game (music fed only on NEED through jitter and
    40 ms stalls: 0 bad samples in 10.6 s; a sample-exact blip ~2 ms after the call; a seamless
    loop; pause / resume in place; ramped volume; one DRAINED with a faded tail; run-out vs
    RESUME; f32 / u8; 44.1 kHz and pitch; limits; tails (largest step 67 of 16000 with the
    program's memory overwritten at once); suspend-image round trip; 96 voices at ~120 us per 4 ms period on the
    host). `test/audio/audio_test.c` (the old paths) unchanged and passing.
    `test/audio/streams_smp_test.c`: mixer and game on two threads with the real L_AUD spinlock
    (USE_SMP=2's split): 80 s, the music in order, no lock-order violations.
- **Stage 5, kernel side (encoded streams) is built**, host-tested, not yet on the Pi:
  - formats (🟧E confirmed the numbers): `PIN_AUDIO_ENC_MP3` 16, `_FLAC` 17, `_AAC` 18 (ADTS
    frames), `_VORBIS` 19 (Ogg), `_OPUS` 20 (reserved: PIN_E_NOTSUP). `fmt.rate` / `channels`
    are 0 (from the stream). `ring_bytes` (16 KB .. 64 MB; 64 KB or more for FLAC), the
    stream_queued result and NEED's value count **compressed bytes**; `low_water_ms` counts the
    decoded audio plus the compressed bytes at the bitrate seen so far (keep it below the ring's
    duration: NEED is edge-triggered);
  - `audio_stream_mark(v, PIN_MARK_TRACK | PIN_MARK_EVENT, id)` marks what is written so far
    (8 pending at most, then PIN_E_NOMEM); `PIN_EV_AUDIO_MARK` 53 (value = id, value2 = the
    voice) comes when the audio there is mixed (up to ~16 ms before it is heard). On PCM
    streams too. A track mark resets the decoder there, with no silence: gapless;
  - `src/kernel/audenc.c` on `src/codec` (upstream files unchanged):

    | Codec | Library | Licence | Gapless / notes |
    |---|---|---|---|
    | MP3 | minimp3 48e3a08 | CC0 | exact: LAME / Xing delay and padding cut |
    | FLAC | dr_flac 0.13.5 | public domain / MIT-0 | exact; metadata (pictures) skipped as it arrives |
    | AAC | faad2 2.11.4 (USE_AAC, already in the kernel) | GPL-2.0+ | ADTS has no delay info |
    | Vorbis | stb_vorbis 1.25 | public domain / MIT | the last page's end trim not applied |
    | Opus | libopus | BSD-3 | not yet: libopus is ~10x the others in code; next if wanted |

  - decoding runs in the audio pump on core 0 (under `USE_SMP=2` only there), on a 96 KB stack
    of its own, under AUDIO_LOCK, at most ~0.5 ms a pump, keeping ~1 s decoded ahead in a
    kernel PCM ring (65536 stereo frames); output is stereo (mono doubled, more channels: the
    first two); a new track's rate takes effect at its first frame;
  - flush = seek: MP3 / AAC / Vorbis resync by themselves, FLAC looks for the next frame sync
    and dr_flac's CRC-8 confirms it; an MP3's end trim is lost after a seek;
  - memory: 4 encoded streams at once system-wide, each ~350 KB of kernel memory (Vorbis
    +384 KB, FLAC + its block buffer); the kernel image grew by 150 KB;
  - audio snapshot v5 carries encoded streams, their decoder state and queued PCM;
    earlier snapshot versions retain the legacy stale-handle behavior for encoded streams;
  - `test/audio/enc_test.c` (fixtures `test/audio/enc`, `make.py`): 3 MP3 tracks of one sine
    give back exactly its 77000 samples (72 dB; 62 / 64 dB at the joins); 2 FLAC tracks exact;
    a 44.1 -> 48 kHz track change; Vorbis 42 dB, AAC 50 dB; FLAC and MP3 resync after a seek;
    400 damaged / cut / noise inputs end without a hang; a stream of 4 MP3 tracks with track
    marks through a 16 KB ring: no gap at the joins, a MARK per track within 750 frames, one
    DRAINED. Decoding costs ~0.5-0.9 ms per second of audio on the host. Not run under ASan
    (it does not start on this Windows host).
- **Later integration:** HQ windowed-sinc resampling, per-program groups,
  file-backed sounds and media-owner rules are implemented; see the worker
  additions below and `media-session.md`. DLNA browser hardware smoke passes,
  while its mock playback integration still needs a successful server connection.
  Echo, Opus and encoded-stream suspend are now implemented below.

## 5. Implementation plan

Each stage ships alone, with host tests, then a Pi slot.

1. **Kernel core, no ABI change.**
   - `audio.c` gets a per-owner voice table with generation handles, rings in owner memory,
     the state machine (STARTING/PLAYING/PAUSED/DRAINED), low-water and drained flags, the
     tail fade, ramps, groups, and s16/f32/u8 fetch.
   - The old ABI is re-expressed on it, behaviour identical (the jitter-buffer tests stay
     green). The mixer stays period-driven on core 0 (🟥F's step 3).
2. **ABI + libpin + docs.**
   - The entries and events (numbers from 🟧E), libpin wrappers
     (`pin_sound_load`, `pin_play`, `pin_stream_*`, `pin_audio_callback`), and
     `abi-reference.md`.
   - The **snake** sample gets sound effects as sounds plus music as a stream.
3. **Events on SMP, suspend, exit, memory accounting.**
   - Per-voice atomic flags, turned into events in `pump()`; the suspend image; the
     force-close fade; quota checks.
4. **Ports.**
   - libpinshell UI sounds become sounds;
   - the emulators get the recommended stream settings (drop their rate-trim);
   - MoonStream becomes a NEED-driven stream;
   - an SDL audio shim.
5. **Encoded streams.**
   - MP3/FLAC/AAC/Opus/Vorbis decode on core 0, track markers and `PIN_EV_AUDIO_MARK`, flush.
   - Then the DLNA microapp, on the music-owner rules.
6. **Effects:** echo, then per-group effects.

## 6. Test plan

- **Host, `test/audio`: a synthetic game.**
  - **Effects:** it loads three sounds (a 0.2 s blip, a 1.5 s explosion, and a looped 0.5 s
    engine hum). It plays them at random frames, up to 6 at once.
  - **Music:** it opens a stream (2 s ring, low-water 250 ms) and writes a ramp signal **only
    on `PIN_EV_AUDIO_NEED`**. Events are handled at simulated pause points every 16.7 ms ± 6
    ms, with a 40 ms stall every 25 frames.
  - **What it checks:**
    - the music ramp has no gap or repeat;
    - every effect starts within one period of its play call and is sample-exact against a
      reference mix;
    - the looped hum has no seam;
    - `PAUSE`/`RESUME` continue at the same frame;
    - a volume change ramps (no step bigger than 1/240 of full scale per sample);
    - `audio_stream_end` gives exactly one `DRAINED`, after the last sample, and the last 2 ms
      fade to zero;
    - an early run-out without `RESUME` gives `DRAINED(1)` and silence, while with `RESUME` the
      stream re-primes;
    - destroying the app frees every handle (stale handles fail).
  - **Load:** 96 voices plus 8 streams mixed per period, under 150 µs on the host as a proxy.
  - **Compatibility:** the current `naive_run` / `stream_run` tests pass unchanged through the
    shim.
  - **Encoded (stage 5):** decode test vectors, and gapless MP3 → FLAC → MP3 against a
    reference concatenation, with the marker event at the right frame.
- **Pi:**
  - Kid Chameleon and a Mega Drive game (shim);
  - snake with effects and music;
  - MoonStream with a video;
  - the 20 s audio summary's per-voice lines (gaps, buffered ms, NEED count, underruns).
  - With `USE_SMP=2`, the same plus game frame times unchanged.

## Decisions (the user, 2026-12-06)

1. **Run-out:** fade and stop by default (`PIN_EV_AUDIO_DRAINED`); emulators and the old API opt
   into `PIN_STREAM_RESUME`. Approved as designed.
2. **This replaces** `docs/audio-api.md`'s voice-mixer and pull-stream APIs (sections 2-4); its
   other decisions stand (float32, kernel Ogg Vorbis, the 12 ms lead, the music-owner rules).
3. **Memory:** no separate audio cap. Sounds and rings count only against the app's overall
   memory budget.

### File-backed sound assets (audio worker, 2026-12-06)

ABI entry128 audio_sound_load_file(path,0) fully loads a relative asset from the
calling program's read-only GAME root. WAV supports PCM unsigned8/signed16 and
float32, mono/stereo; Ogg Vorbis uses the kernel decoder. Files are limited to
16MiB compressed and64MiB decoded per asset as bounded decoder work guards.
There is no separate per-owner audio memory quota; owned PCM is accounted
per owner and allocations fail when the available kernel heap is exhausted. Unsupported flags/formats return PIN_E_NOTSUP; malformed assets
return PIN_E_INVAL and allocation failures return PIN_E_NOMEM. No decode or
filesystem work runs in the mixer IRQ. File sounds own their PCM and survive
caller buffer changes; freeing a sound or exiting frees that memory. Audio
snapshot v2 stores owned PCM and rebinds playing voices on restore, retaining
legacy v1 support for borrowed sounds. Fully decoded Vorbis retains the existing
stream decoder's end-trim limitation. Streamed file-sound flags remain unsupported;
use audio_stream_create with the existing encoded formats for long tracks.

### Per-program audio groups (rc14, entry149)

`audio_group_set(group, op, value, ramp_ms)` controls SFX0, MUSIC1, VOICE2 or UI3
for the calling program. VOLUME1 and DUCK3 take a gain0..65536 and multiply with
voice volume; PAUSE2 takes0/1. Pausing fades to silence, freezes source timelines
and preserves individually paused voices. New voices inherit the group settings.
Zero ramp uses a5ms minimum; other durations1..60000ms reach their target at the
requested time, including long ramps smaller than one integer gain unit per frame.
Settings and in-progress ramps survive audio snapshot v3; v1/v2 readers remain.
Invalid arguments return PIN_E_INVAL; a full owner-state table returns PIN_E_NOMEM.
There is no extra permission or cross-program access. Exit resets owner state.
Host tests cover gain multiplication, group/owner isolation, pause/future voices,
individual pause preservation, two-second ramp timing, suspend and invalid args.
Slots146..148 remain reserved on this worker until root integrates migration.


### Ogg Opus encoded streams (format20)

The kernel now decodes Ogg Opus using upstream libopus1.6.1's portable fixed-point
implementation (BSD-3-Clause, source and provenance in src/opus). Mapping family0,
mono/stereo and packets up to120ms are supported, producing48kHz stereo S16.
The Ogg reader bounds pages and packets, validates CRCs, accepts input rings
smaller than a page, reassembles continued packets, applies OpusHead pre-skip,
header output gain and final EOS granule trimming. Track markers reset state for
exact queued lengths. Seek flush retains header configuration and resynchronizes
at a page boundary; end trimming after an arbitrary seek is not sample-exact.
One selected logical stream is supported; chained tracks use stream TRACK markers.

Fixtures cover exact48,000-frame mono playback through a257-byte wrapping ring,
120ms stereo packets with15,024-frame final duration, track reset, damaged/cut
input and real encoded handle-stream drain. Generic fixed-point host tone quality
is46.2dB against the original997Hz sine. Pi decoder CPU/stack smoke remains pending.

### Echo effect (existing voice_cfg.effect1)

PIN_AUDIO_EFFECT_ECHO applies a bounded stereo250ms delay,50% wet and25%
feedback at the mixer output rate. It works on sounds, PCM streams and encoded
streams before voice/group gain. Finished sounds and explicitly ended streams
keep a1s effect tail before STOPPED/DRAINED; an unexpected stream starvation
retains the existing run-out behavior. Explicit stop fades immediately, and
flush/replay clear the old delay line. Pause, owner hold and group pause freeze
its history. Delay memory is allocated before mixing, accounted to the owner,
and freed on destroy/sound-free/reuse/exit; there is no separate audio-memory
quota. Snapshot v4 stores validated delay history, cursor and tail remainder,
and retains readers for audio snapshots v1-v3. Effect-parameter changes and
per-group effect chains are not exposed in this first preset.

Host impulse tests verify exact delay/wet/feedback samples, bounded one-shot
and stream tails, cleanup and sample-exact suspend continuation. A96-voice HQ
mono+echo test measured304-320us per4ms period against the unchanged600us budget;
it also prompted a contiguous mono SIMD resampler path, preserving analytic
quality checks. Pi listening/CPU evidence for this preset remains pending.

### Exact encoded-stream suspend (audio snapshot v5)

MP3, native FLAC, Ogg Vorbis, ADTS AAC (LC, SBR and parametric stereo) and Ogg
Opus preserve their decoder histories, decoded PCM queue, compressed byte
cursors, pending markers, resampler history and original handle. The compressed
ring stays in the program's restored memory. Kernel-owned decoder allocations
and PCM receive new addresses; declared pointer fields are rebound explicitly.
PCM/scalar words are never scanned for values that resemble pointers.

FLAC and FAAD heaps use typed allocation graphs; the Vorbis arena enumerates
its actual upstream private types. Opus uses its contiguous decoder state,
validating layout and static mode identity. Immutable codec tables stay at the
same addresses: suspend already requires the exact kernel SHA256, and decoder
records additionally check format, layout version and kernel identity. Changing
decoder configuration requires updating the schema; unsupported FAAD profiles
fail compilation. Allocation sizes, graph counts, relocation bounds, duplicate
fields and complete schema traversal are checked before adoption. A32MiB
serialized-decoder work bound protects loading; it is not a per-owner audio
quota. Readers for audio snapshots v1-v4 remain available.

Host tests compare bit-identical remaining PCM after cloning each decoder while
its original heap is still allocated, including HE-AACv2 and120ms Opus packets.
Full voice round trips preserve the handle and buffered timeline, reproduce
the mixer PCM/ramp exactly, cross a pending track marker and drain normally.
Graph tests cover cycles, opaque PCM words, transfer/cleanup, every truncation
of a small graph and corrupt/duplicate/unvisited relocation records. Hardware
power-cycle resume remains pending.
