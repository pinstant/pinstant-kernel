# The owner filter: muffled and shut programs

A program's audio can be put "outside the club": a low-pass filter closes
over everything that program plays, and opens again later. The program does
not know. It is done in the kernel mixer (`src/kernel/audio.c`,
`src/kernel/audio_filter.h`), per program, with a smooth ramp between any two
of three states.

| State | Constant | What is heard |
|---|---|---|
| open | `AX_FILTER_OPEN` (0) | the program as it is; the mixer's output is bit-exact with no filter |
| muffled | `AX_FILTER_MUFFLED` (1) | 4-pole low-pass at 300 Hz, -6 dB (both tunable) |
| closed | `AX_FILTER_CLOSED` (2) | silence; streams are still consumed at their normal rate |

The numbers equal `PIN_LIVE_AUDIO_*` of the live-dash design.

## Interface (kernel only; no ABI table change)

```c
int  ax_owner_filter(const void *owner, uint32_t mode, uint32_t ramp_ms);
int  ax_owner_filter_paused(const void *owner, uint32_t ramp_ms);
int  ax_owner_filter_mode(const void *owner);
int  ax_owner_filter_exempt(const void *owner, int on);
void ax_filter_tune(uint32_t muffled_hz, uint32_t muffled_gain_q12);
void ax_filter_set_ramp(uint32_t ramp_ms);
void ax_filter_info(struct ax_filter_info *out);
uint32_t ax_filter_bench(uint32_t frames);
```

- `owner` is the program (`struct prog *`), as for `ax_owner_hold`.
  `ax_owner_hold` keeps its meaning.
- `ramp_ms` 0 = the default ramp (300 ms); otherwise 5..60000. A call in the
  middle of a ramp starts the new ramp from where the old one is: no jump in
  cutoff or gain, whatever the direction.
- Returns 0, or `PIN_E_INVAL` for a null owner, an unknown mode or a ramp
  over 60 s. Callable from any core.
- An exempt owner (below): MUFFLED and CLOSED return 0 and do nothing. OPEN
  always applies.
- `ax_owner_filter_paused` is MUFFLED for a program that stops running while
  it is muffled (the mini-dash over a stopped game). Its fed PCM streams hold
  only 8..25 ms of queued audio; they are swept shut inside that, so the
  stream ends in a fade and not a cut. Everything the kernel keeps playing
  for it (loops, decoded music) goes to MUFFLED. The next
  `ax_owner_filter(owner, AX_FILTER_OPEN, ...)` opens both; a stream that
  starts again joins the ramp where it is.
- `ax_filter_tune` sets the MUFFLED target for every program (60..8000 Hz,
  gain Q12, 4096 = 0 dB). A program that is muffled follows within 100 ms.

`PLV1.audio(mode, ramp_ms)` of the live-dash is
`ax_owner_filter(&progs[SLOT_GAME], mode, ramp_ms)`.

Policy lives in `src/kernel/audio_filter_ctl.c`, so the mixer's host tests
link without programs, settings or media sessions:

- `audio_filter_policy_exempt(owner)`: a program with a media session, or a
  background music instance, is exempt (media programs are not muffled).
- `audio_filter_settings_apply()`: the stored tuning into the mixer.
- `audio_overlay_pause(p, live)` / `audio_overlay_resume(p)`: the mini-dash
  hook.

## What is filtered

- Every voice and stream a program owns, also ones it starts later (they
  start at the program's present state, in the middle of a ramp too), and
  the 5 ms tail of a voice it stops.
- Its legacy PCM stream (`audio_open`; emulators and SDL ports use this):
  `abi.c` tags it with `audio_stream_set_filter_owner`.
- Not filtered: system and UI sounds (kernel voices without an owner: the
  boot cue, navigation sounds, the mini-dash itself), and the Quake port
  built into the kernel (its stream has no owner).
- The remote viewer's audio tap reads the mixed output, so a viewer hears
  what the console plays, muffle included.
- Output: HDMI. The kernel has no Bluetooth audio output today (Bluetooth is
  controllers); a later one gets the same mixed output.
- Master mute (`audio_mute`) is separate and sits after the filter.

## Lifetime

- Program exit: `ax_owner_gone` removes its filter state. Voices that are
  fading out keep their filter to the end. The next program in the slot
  starts open.
- Suspend in RAM (`ax_owner_hold`): the state is kept; on release the voices
  restart at it.
- Snapshot restore: a restored program starts open. The shell applies the
  state it wants after the restore.
- A voice that was not mixed for more than 50 ms (stopped, starved, held)
  rejoins the program's ramp where the ramp is now.

## The filter

Two cascaded state-variable sections in the trapezoidal (zero-delay
feedback) form, Q 0.5412 and 1.3066: a 4-pole Butterworth, 24 dB per octave.
Reasons:

- This form stays stable and free of jumps while its cutoff moves every few
  samples. A direct-form biquad does not.
- 12 dB per octave leaves hi-hats audible at 300 Hz. 24 dB does not.
- Integer arithmetic only (samples with 11 fraction bits in 32-bit states,
  Q30 coefficients, 64-bit products with rounding): the same result on the
  Pi and in the host tests, no denormals, and silence in reaches exact
  silence out (within 15 ms at 300 Hz, 109 ms at 40 Hz).

The cutoff moves on a logarithmic scale (73 table entries, 1/8 octave,
40 Hz..20.5 kHz, interpolated; `tools/make_audio_filter.py` writes
`audio_filter_tab.inc`) and is updated every 32 frames. The gain moves
linearly every frame. Going to or from open, the last 128 frames cross-fade
between the filtered and the direct signal, so the bypass is exact. A closed
voice computes nothing.

## Settings

`sys:/system/settings.json`:

```json
"audio_muffle": { "minidash": true, "cutoff_hz": 300, "gain_db": -6, "ramp_ms": 300 }
```

Mini-dash > Settings has four rows: Muffle game sound here (Off, On),
Muffle tone (150 Hz .. 1 kHz), Muffle level (-3 .. -18 dB), Muffle fade
(100 ms .. 1 s). A change applies at once, so it can be tuned by ear with
the panel open over a game.

## The mini-dash

`abi.c` called `audio_mute(1)` when the panel opened and `audio_mute(0)`
when it closed. It now calls `audio_overlay_pause(p, live)` and
`audio_overlay_resume(p)`:

- Setting on, a game or app in front, not exempt: the program is muffled
  (`ax_owner_filter_paused`, or `ax_owner_filter(MUFFLED)` when it keeps
  running under the panel) and opened again on close. Nothing is muted, so
  the panel's own sounds stay clear.
- Setting off, the shell, or an exempt program: the old mute.

## Debug control and counters

`/v1/perf` has `"audio_filter": { "voices", "closed", "frames", "calls", "mix_us" }`:
voices filtering now, voices shut, voice-frames filtered since boot, mixer
calls that filtered, and microseconds spent in filtered voices' mixing.

`/v1/debug/audio/filter` (paired, developer): GET reports. POST takes

| Query | Effect |
|---|---|
| `mode=open\|muffled\|closed` `[ramp=ms]` `[slot=N]` | set the game (or the program in front) |
| `hz=N` `db=N` | the MUFFLED target, live, not stored |
| `default_ramp=ms` | the default ramp |
| `exempt=0\|1` | the explicit exemption flag |
| `bench=frames` | time the filter on the console: `bench_ns_per_frame_x100` |

`pinctl audio-filter` (SDK branch `audio-muffle`) wraps it.

## Cost

One muffled voice costs 12 ns per stereo frame on the x86 host: 0.06 % of a
core. The A72 build of `flt_frame` is about 190 instructions with 20
multiplies per frame; the estimate is 40..50 ns, 0.2 % of core 0 per muffled
voice. A game with 4 voices: under 1 %. The worst case, 32 voices: about
6 %. Open and closed voices cost nothing. Measure on the console with
`bench=480000`.

## Tests

`test/audio/filter_test.c` (run by `test/audio/build.sh`): bypass
bit-exactness, independence of programs, the response at 50 Hz..5 kHz
against the ideal Butterworth, steps in 800 interrupted ramps, silence and
stream consumption when shut, ten minutes of noise, exemption, new voices,
exit and hold in mid-ramp, the mini-dash over a stopped and a live game
through the real refill, cost. `FILTER_PREVIEWS=dir` also writes WAV files
to listen to.

## Hardware test list

1. HDMI, emulator game (legacy PCM stream): open the mini-dash. The sound
   sweeps down and ends in a fade, with no click. Close: it blooms back.
2. HDMI, a game with kernel-mixed music or loops (a Vulkan game): open the
   mini-dash. The music goes on, muffled, at half level. Close: it opens
   over 300 ms.
3. Open and close the mini-dash fast, ten times. No click, no stuck muffle.
4. Navigation sounds in the mini-dash are clear while the game is muffled.
5. Settings: change tone, level and fade with a game muffled; each applies
   at once. Turn the setting off: the panel mutes as before.
6. A media app in front (media session): the mini-dash does not muffle it.
7. Quit the game from the mini-dash, start another: it starts open.
8. Suspend to the dashboard and resume: audio comes back open.
9. `pinctl audio-filter --mode closed`, then `muffled`, then `open`, during
   play: silence, the muffle, and the game again, each with a ramp.
10. `pinctl audio-filter --bench 480000` and `pinctl perf --json` while
    muffled: record `bench_ns_per_frame_x100` and `audio_filter.mix_us`;
    core 0 load stays within a few percent of the open state.
11. Remote viewer with audio: it hears the muffle.
12. Bluetooth controller connected and in use during the sweeps: no audio
    dropouts (audio and Bluetooth share core 0).
13. Tuning by ear: 150, 300, 600 Hz and -3, -6, -12 dB; choose the default.
