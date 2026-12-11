# Audio API v2: a proper mixer, pull streams, and DMA-driven timing

Design proposal (⬜H, 2026-12-06). **Approved by the user 2026-12-06 (float32 input, kernel Ogg Vorbis decode, 12 ms lead on one core); not implemented yet. Microapp music (section 5) added the same day, design only.**
GPL-2.0 (this project). The ABI parts are proposals for 🟧E.

> **Superseded in part (2026-12-06):** sections 2-4 (the voice mixer, pull streams, push
> compatibility) are replaced by **`docs/audio-streams.md`** (the user's stream/sound model with
> handles, MonoGame-style). The DMA period timing (section 1, done), the music stream and owner
> rules (section 5), float32 input, kernel Ogg Vorbis and the 12 ms lead still stand.

The user asked: "do we have a 'proper' audio api? with mixing etc, and callbacks so the OS can
request more buffer or the app can see how much buffer is needed? using timers feels...awful."

## Where we are (rc8 kernel + `audio-timer`)

- **ABI:** one push stream per app (`audio_open` / `audio_write` / `audio_queued` /
  `audio_close`). Any rate is resampled linearly to 48 kHz stereo s16. There is no per-sound
  control, so engines mix themselves and push one stream.
- **Kernel mixer:** 16 voices (4 streams, 12 samples and tones), a shadow ring for 2 ms-latency
  sound starts, and stream continuity (d9bbcb4).
- **Refill:** a 2 ms CPU timer, the EL1 virtual timer CNTV, tops up the HDMI DMA ring (a 32 ms
  lead; streams are mixed 16 ms ahead). It works, at 0.1 % of a core, but it polls: it wakes 500
  times a second whether or not the DMA needs anything, and its timing is unrelated to the
  hardware's.
- **What apps can't do:**
  - ask how much audio is needed, or be told when to produce it;
  - play a loaded sound without mixing it themselves;
  - know their real output latency.

## Goals

1. **The hardware drives the timing.** The DMA's own "period done" interrupt triggers mixing,
   not a CPU timer.
2. **An OS mixer good enough that most games never mix themselves:**
   - sounds loaded once, then play, stop, loop, volume, pan, pitch;
   - groups (music, effects, voice, UI) with their own volume, pause and duck;
   - streamed music (Ogg Vorbis);
   - sample-accurate start times.
3. **Self-mixing engines** (Quake, emulators, MoonStream) get a **pull** model: "give me N
   frames", with queryable latency and free space. The work runs in the app, never in the IRQ.
4. **The push stream still works unchanged** (a compatibility layer), so no existing package
   breaks.
5. **Latency targets** (from a play call or an input event to sound at the HDMI pins):
   - UI and effect sounds: ≤ 6 ms on one core, ≤ 4 ms with SMP;
   - pull streams: period × 2 + the app's own buffer;
   - music: whatever is cheapest, about 50 ms.

## 1. Timing: the DMA period interrupt

- **Ring structure:** the ring stays a loop of control blocks, but **one period = one IEC958
  block = 192 frames = 4 ms**; that structure already exists. The "clear" control block after
  each period gets `TI.INTEN`. The DMA then raises its channel interrupt (GIC SPI for legacy DMA
  channel 4; check the number against the DT's `dma` node before wiring it) **exactly when a
  period has been played and cleared**.
- **The interrupt handler does only the minimum:**
  - acknowledge `CS.INT`;
  - advance the hardware position by exactly one period. No more position reads from
    `CONBLK`/`SOURCE`, so no torn reads, and the position stays exact for as long as the ring
    runs;
  - mix the next period into the slot `lead` periods ahead.
- **Lead:**
  - 2 periods (8 ms) under SMP, where the mixer runs on core 0;
  - 3 periods (12 ms) on one core;
  - the ring stays 48 periods (192 ms) as a safety margin, so a lost interrupt costs silence,
    never garbage.
- **Mixing cost:** 192 frames × the active voices is about 5–30 µs at 1.8 GHz, the same order as
  today's timer refill but 250 times a second instead of 500, and only while audio is open.
  With no voices and no streams, the handler writes nothing (the ring's clear blocks already
  play silence), and the interrupt can be masked entirely while nothing is playing.
- **One core, today:** the period interrupt runs on core 0 with the same rules as the current
  timer hook: it masks around the mixer's state, and nothing else in the kernel is entered from
  it. It replaces CNTV; PPI 27 is freed.
- **SMP stage 2:** the interrupt targets core 0 (all SPIs do, per the SMP design), and the
  mixer is core 0's alone. Games on cores 1–3 talk to it only through lock-free rings (below).
- **Backstop:** if a period interrupt is ever late by more than one period (interrupts masked
  somewhere), the next one mixes the missed periods in one go, and a counter goes up. The
  frame-loop backstop and the 100 ms lead mode can then be deleted.

## 2. The OS voice mixer (new ABI)

**Sounds** are PCM, s16 or float32 (mono or stereo, any rate), loaded once into kernel-owned,
non-cacheable pool memory. The app's buffer is copied, so the app may free it.

```c
typedef int32_t pin_sound_t;    /* >= 0, or PIN_E_* */
typedef int32_t pin_voice_t;    /* >= 0, generation in the high bits, so a stale handle fails */

pin_sound_t sound_load(const void *pcm, uint32_t frames, const struct pin_sound_fmt *fmt);
pin_sound_t sound_load_file(const char *path, uint32_t flags);   /* .wav / .ogg; decoded fully, or kept compressed with PIN_SOUND_STREAMED */
int  sound_free(pin_sound_t s);                                   /* voices playing it stop first */

struct pin_play {               /* every field has a sane 0 default */
    uint32_t size;
    uint32_t group;             /* PIN_GROUP_SFX (0), MUSIC, VOICE, UI */
    int32_t  volume;            /* 0..65536 (1.0 = 65536) */
    int32_t  pan;               /* -32768..32767 */
    uint32_t pitch;             /* 16.16 rate factor, 0 = 1.0 */
    uint32_t loop_start, loop_end;    /* frames; loop_end 0 = no loop */
    uint64_t start_frame;       /* output frame to start at (sample-accurate), 0 = as soon as possible */
    uint32_t fade_in_ms;
    uint32_t priority;          /* steal order when the voices run out */
};
pin_voice_t voice_play(pin_sound_t s, const struct pin_play *p);
int  voice_stop(pin_voice_t v, uint32_t fade_out_ms);
int  voice_set(pin_voice_t v, uint32_t what, int32_t value, uint32_t ramp_ms);   /* VOLUME / PAN / PITCH */
int  voice_state(pin_voice_t v, struct pin_voice_state *out);                   /* playing?, position */
int  group_set(uint32_t group, uint32_t what, int32_t value, uint32_t ramp_ms); /* VOLUME / PAUSE / DUCK */
uint64_t audio_clock(void);     /* output frames played since audio_open: the sample-accurate timeline */
```

- **Capacity:** 64 voices per app (the kernel mixes up to 96 across the app, the shell's UI
  sounds and system sounds).
- **Stealing:** when voices run out, the lowest-priority, quietest voice is stolen.
- **Resampling:** linear, as now, plus an optional 4-tap cubic per voice (`PIN_PLAY_HQ`), at
  about twice the cost.
- **Mixing:** done in int32 per period with a soft limiter on the master bus instead of hard
  clipping.
- **Calls never block.** They post to a per-app command ring that the mixer drains at the start
  of each period. A `voice_play` with `start_frame` 0 starts in the next period mixed, at most
  lead + 1 period away (≤ 12–16 ms). With `start_frame` set it starts exactly on that frame, if
  that frame is still ahead of the written lead.
- **Streamed music** (`PIN_SOUND_STREAMED`):
  - the Ogg Vorbis file stays compressed in memory, or is read in chunks from the card;
  - core 0 decodes it a few periods ahead with stb_vorbis (public domain), so the app's cores
    pay nothing;
  - on one core that decode is about 1–2 % of a core per stream, which is acceptable for one
    music track.
- **Groups** give the shell what it needs: the mini-dash ducks the game's groups (instead of
  muting everything), and a "music volume" setting becomes possible.

## 3. Pull streams for self-mixing engines

```c
struct pin_audio_pull {
    uint32_t size, rate, channels, format;   /* format: PIN_AUDIO_S16 or PIN_AUDIO_F32 */
    uint32_t period_frames;                  /* in: wanted; out: granted (a multiple of 192 at 48 kHz) */
    uint32_t periods;                        /* ring depth, 2..8 (latency = periods x period) */
};
int  audio_pull_open(struct pin_audio_pull *cfg);
/* The app's side of a lock-free SPSC ring in shared memory: */
int  audio_pull_avail(void);                 /* frames that can be written now */
int  audio_pull_write(const void *frames, uint32_t n);
int  audio_latency(struct pin_audio_latency *out);   /* queued, hardware lead, total ns; underruns */
```

- **The request:** the kernel sends **`PIN_EV_AUDIO_NEED`** (value = frames needed now) when
  the app's ring falls to `periods − 1`. For engines with an event loop, that is the "OS asks
  for more" callback, without running app code in an interrupt.
- **Threading rule:** app code never runs in the interrupt, or on core 0.
  - **Single core:** the event is handled at the next pause point (`wait_vsync` /
    `event_poll`). So the app must keep `periods` deep enough to cover its own frame:
    3 × 4 ms = 12 ms + one frame.
  - **SMP:** an optional **audio job** (`audio_pull_job(fn, user)`) runs `fn(user, frames, n)`
    on a worker core (2 or 3; the same job mechanism as `docs/smp-design.md` §8) as soon as
    `PIN_EV_AUDIO_NEED` fires. The engine mixes there and returns, without waiting for its main
    loop. That gives 8–12 ms total latency for Quake or an emulator, independent of its frame
    rate.
- **Data path:** the ring's memory is mapped into the app (non-cacheable pool memory, like
  today's display BOs), so `audio_pull_write` is a memcpy plus an index store, with no kernel
  entry.
- **Resampling:** done by the kernel if the rate isn't 48 kHz. An emulator can open at 48 kHz
  and do its own high-quality resampling instead.
- **Rate matching:** `audio_latency()` reports the measured DMA rate against the app's
  `time_us()`. An emulator syncing to video can then nudge its resampler instead of dropping or
  repeating frames.

## 4. The push stream: compatibility

`audio_open` / `audio_write` / `audio_queued` / `audio_close` keep their rc4 meaning. In the
kernel they become a pull stream whose producer is the queue: "write what you have, the
kernel plays it". The rules stay the same: never blocks, underrun = silence, continuity
between writes (d9bbcb4) and the 16 ms stream lead. Old packages notice nothing, except lower
latency.

## 5. Background music from microapps (streaming music clients)

The user: "microapps should be able to do audio; one great use would be streaming music
clients." Microapps (🟥F's `guest.c` / `bgsched.c`) get a tick every 10 frames with a 2 ms
budget, during games too. Audio must fit that: **the microapp feeds, the kernel plays.**

- **A music stream:**
  - `audio_music_open(&cfg)` opens one per microapp, allowed by a manifest permission
    `audio.background`; only one plays at a time, system-wide.
  - **Big buffer, compressed input:** the microapp pushes the *encoded* stream into a 256 KB
    ring, about 15 s of 128 kbit/s audio. So a tick every ~167 ms with 2 ms of time is plenty:
    it moves network bytes into the ring and never decodes.
  - **PCM is accepted too,** into a 2 s ring (384 KB at 48 kHz stereo s16).
- **Codecs, decoded by the kernel on core 0:**

  | Codec | Library | Licence |
  |---|---|---|
  | Ogg Vorbis | stb_vorbis | public domain / MIT |
  | Opus (Ogg or raw packets) | libopus | BSD-3 |
  | MP3 | minimp3 | CC0; the patents have expired |

  - **AAC:** only with faad2 (GPL-2.0-or-later, compatible). fdk-aac's licence is incompatible
    with GPL-2.0, so it's out. AAC patent pools may still apply to distribution, so it's off by
    default until the user decides.
  - **Decode budget:**
    - one core: bounded slices in the frame pump (≤ 0.5 ms per frame);
    - SMP: core 0 decodes ahead freely.
    - Vorbis/Opus/MP3 at 48 kHz stereo is about 1–3 % of an A72 core.
  - Decoded PCM goes into the music voice's own 1 s PCM buffer. That buffer, not the
    microapp's tick, is what rides out a 300 ms game-launch stall.
- **Group MUSIC:**
  - **User volume:** a Settings slider.
  - **Optional ducking** (−12 dB with a 200 ms ramp) while the game's VOICE group plays, or
    always under game audio if the user prefers.
  - **The stream outlives game launches and exits:** it belongs to the microapp's resident
    background instance, not to the foreground program. So a game starting or quitting doesn't
    stop it.
  - **Stops cleanly** (a 50 ms fade) when the microapp is killed, parked or uninstalled; the
    kernel owns the voice, so a dead microapp can't leave it stuck.
  - **Pauses** on request, and automatically while a game holds `audio_exclusive` (a flag for
    rhythm games that want silence).
- **Now playing and transport:**
  - `audio_music_meta(&{title, artist, album, art_bo, duration_ms, position_ms, can_next, can_prev})`.
    The mini-dash shows it with play/pause/next/previous buttons, and so does the dashboard's
    status area.
  - Buttons and **media keys** (the K400's play/pause/next/volume, HID Consumer page 0x0C:
    0xCD, 0xB5, 0xB6, 0xE9/0xEA) arrive in the microapp as `PIN_EV_MEDIA` (value = PLAY_PAUSE /
    NEXT / PREV / STOP) on its next tick.
  - Volume keys change the MUSIC group directly in the kernel, so the response is instant.
  - Pause and play act at once in the kernel (a ramp on the voice). The microapp is told
    afterwards, so it can stop fetching.
- **Network streaming** stays in the microapp, through its existing net calls (TCP/HTTP or UDP)
  within its budget. The kernel never fetches.
- **ABI** (rc9+ proposal for 🟧E): `audio_music_open` / `_write` (encoded bytes or PCM) /
  `_space` / `_state` (buffered ms, decoder errors, underruns) / `_meta` / `_close`, plus
  `PIN_EV_MEDIA`. Microapps get only these from the audio group: no voices, no pull stream.

### 5a. One music owner, and games yield to the user's music

The user: "the sdk should be able to tell a game that the OS is playing music - and thus it
shouldnt play its own - and apps that use the built in ogg streaming HAVE to obey it - trying
to stream when an app is already streaming is denied."

- **One owner at a time.** The kernel's built-in music stream (Ogg Vorbis / Opus / MP3 / PCM,
  section 5) has a single owner: a music microapp, or a game using it for its own soundtrack.
  - `audio_music_open()` while another program owns it returns **`PIN_E_MUSIC_OWNED`** (new
    error, proposed −25). It is denied, never taken over, so a game cannot start its music over
    the user's.
  - Ownership ends with `audio_music_close()`, or when the owner exits or is killed or parked
    (the kernel closes it with a 50 ms fade).
  - A game's own music stream ends when the game exits. A microapp's stream survives game launches.
- **Query:**
  `int audio_music_state(pin_music_state *out)` fills:
  - `playing` (0/1);
  - `paused`;
  - `owner_kind`: NONE / MICROAPP / GAME / SYSTEM;
  - `owner_id[64]`: the app id;
  - `is_background`: 1 when the user's background music (a microapp) owns it.
- **Event:** `PIN_EV_MUSIC_CHANGED` (value = the new `is_background`) goes to the foreground
  program whenever the owner changes or playback starts, stops or pauses.
- **Games:**
  - **SDK guidance:** at start and on `PIN_EV_MUSIC_CHANGED`, a game checks `is_background`.
    While it is set, the game skips its own soundtrack and keeps its sound effects.
  - libpin helper: `pin_music_should_play()`.
  - **Advisory** for games that mix music into their own raw stream or voices: the kernel can't
    tell music from effects there.
  - **Enforced** for games that use the built-in music stream: their `audio_music_open` is
    denied while the user's music owns it.
- **Hand-back:** when the background owner stops or exits, `PIN_EV_MUSIC_CHANGED` fires with
  `is_background = 0`, so games resume their music (libpin can do this for games that registered
  a soundtrack through the built-in stream).
- **Manifest (optional):** a game declares `"music": "replaceable"`, meaning it honours the
  above. The store and dashboard can show "plays your music". Games without the flag get nothing
  enforced beyond the built-in stream denial.

### ABI proposal list (rc9+, for 🟧E)

| Name | Signature | Notes |
|---|---|---|
| `audio_music_open` | `int (const pin_music_cfg *cfg)` | codec, rate, ring size; `PIN_E_MUSIC_OWNED` if owned, `PIN_E_PERM` without `audio.background` (microapps) |
| `audio_music_write` | `int (const void *bytes, uint32_t n)` | encoded bytes or PCM; returns bytes taken |
| `audio_music_space` | `uint32_t (void)` | free ring bytes |
| `audio_music_ctl` | `int (int op)` | PLAY / PAUSE / STOP (owner only) |
| `audio_music_meta` | `int (const pin_music_meta *m)` | title/artist/album/art/duration/position/can_next/can_prev (owner only) |
| `audio_music_state` | `int (pin_music_state *out)` | any program |
| `audio_music_close` | `int (void)` | owner only |
| `PIN_EV_MUSIC_CHANGED` | event | value = `is_background` |
| `PIN_EV_MEDIA` | event | to the music owner: PLAY_PAUSE / NEXT / PREV / STOP |
| `PIN_E_MUSIC_OWNED` | error −25 | another program owns the music stream |
| manifest `"music": "replaceable"` | string | game yields its soundtrack to background music |

## Memory

| Item | Size |
|---|---|
| Ring (192 ms) + shadow | 74 KB + 37 KB (as today) |
| Per-app voice table (64) and command ring | ~8 KB |
| Loaded sounds | the app's pool allocation, charged to its memory limit (1 MB = 11 s mono at 48 kHz) |
| Pull ring | `periods × period × 4` bytes: 3 KB at 4 × 192 frames, 16-bit stereo |
| Streamed music | the compressed file + a 16 KB decode buffer per stream |
| Microapp music stream | 256 KB encoded ring + 192 KB (1 s) decoded PCM, one system-wide |

## Migration

| Who | Now | Step 1 (period IRQ, kernel only) | Step 2 (new ABI) |
|---|---|---|---|
| Kernel `audio.c` | CNTV timer + frame loop | Replace both with the DMA period IRQ. The push ABI is unchanged. | Voice mixer, groups, pull streams |
| libpinshell UI sounds | Mixes its own stream, 33 ms queue | Unchanged (it gets the 16 ms stream lead) | `sound_load` once, `voice_play(group UI)`: ≤ 6 ms, and the queue logic is deleted |
| Quake v4 `snd_pin.c` (SDK port; today `snd_null.c`) | No sound | Write it on the push stream now (as the kernel's `src/quake/snd_pi.c` does) | Switch to the pull stream with an audio job: Quake's `S_PaintChannels` runs on core 2, about 12 ms latency |
| Emulators (Game Boy, Atari 2600, Doom) | Push one frame's worth per frame | Unchanged | Pull stream, with rate matching from `audio_latency()` |
| MoonStream | (planned) | Push stream | Pull stream at 48 kHz, decoding Opus straight into the ring |
| Simple games | Mix themselves or have no sound | | `sound_load_file("sfx/jump.wav")` + `voice_play`: no mixer code at all |

**Order:**
1. Period IRQ in the kernel (invisible to apps, and deletes the timer and the frame-loop
   backstop).
2. Voice mixer + groups (UI sounds first, so the shell proves it).
3. Pull streams + `PIN_EV_AUDIO_NEED`.
4. Audio jobs (after SMP stage 2).
5. Ogg music; then the microapp music stream (Vorbis/Opus/MP3 decode, MUSIC group, mini-dash
   now-playing, media keys).

Each step ships alone.

## Decisions (user, 2026-12-06)

1. **Float32 input:** yes (`PIN_AUDIO_F32` alongside s16).
2. **Ogg Vorbis decoded in the kernel:** yes.
3. **12 ms lead on one core:** yes. So the DMA period IRQ must never be masked for more than
   8 ms. Anything that masks IRQs that long is a bug: the mixer counts late periods and logs
   the code that held them off.
