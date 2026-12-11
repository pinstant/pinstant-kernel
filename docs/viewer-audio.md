# Browser viewer sound

The `/view` page starts muted. Click **Unmute** after connecting; **Mute**,
sign-out, page hide, screen disconnect or audio errors stop the audio socket,
all scheduled sources and its AudioContext. Returning to the page or reconnecting
the picture never restarts sound automatically. This mirrors console output;
it does not change the console volume/mute or access a microphone.

## Wire protocol

`GET /v1/view/audio` upgrades a separate WebSocket. It consumes one of the four
existing remote connection slots, avoiding JPEG head-of-line blocking without
increasing that limit. Authenticate identically to `/v1/view`: an accepted paired
Bearer header or first text frame `auth <64 hex token>`. Existing browser viewer
tokens are accepted. Capture cannot start before authentication. There is one
audio listener; a second gets close 4009, bad authentication 4001. The audio-only
socket ignores all input commands.

Greeting: `audio 1 48000 2 s16le 960`. Each binary message is 3872 bytes:

| Byte | Type, little endian | Meaning |
| --- | --- | --- |
| 0 | 4 ASCII bytes | `PAUD` |
| 4 | u32 | wrapping packet sequence |
| 8 | u32 | sample rate 48000 |
| 12 | u16 | channels 2 |
| 14 | u16 | bits 16, signed PCM |
| 16 | u32 | frames 960 (20 ms) |
| 20 | u32 | flags: 1 discontinuity, 2 monitor overflow |
| 24 | u64 | absolute first played frame |
| 32 | 3840 bytes | interleaved stereo S16LE |

Client text `a` returns one playback credit. Four credits (80 ms of content) are
available initially and capped at four. The browser acknowledges after a source
plays, or when it deliberately discards a queued source. Any outstanding packet
without playback acknowledgement for 200 ms disables capture and aborts the audio
connection, including startup/no-output or a first packet stuck in TCP. Retrying requires Unmute.

## Bounds and ownership

`audio.c` taps its final shadow ring beside existing developer capture, after
DMA advances and before refilling. The samples have final voice/group/master/
mute gains and all mixed streams/effects. It neither consumes voice input nor
changes HDMI writes. Known DMA laps/position glitches invalidate partial monitor
blocks. The tap caps each invocation to the newest 960 frames. No allocation,
codec, filesystem or network operation runs in the IRQ. Disabled cost is one
conditional call and atomic enabled check.

`audio_monitor.c` holds eight completed packets plus one producer-only partial
block, about 34 KiB static storage. Only the mixer producer accesses partial state,
already serialized by L_AUD/IRQ masking. Completed slots, head and tail use a
try-only atomic acquire/release lock. Both writer and reader abandon work on
contention; the writer never waits for the network. A slow consumer gets the
newest packet and drops older audio. Sequence/flags mark discontinuities.
Consent changes advance an atomic epoch; old-epoch packets cannot be returned
in a new session. Network consent/take calls have one network owner.

`view_audio.c` has one immutable send buffer until TCP accepts the complete
message. Remote services that one audio socket before JPEG/file producers and
sends at most one new packet per connection iteration under its unchanged global
time budget; other connections retain their existing order. Credits stop further packet production; stalled credits
stop the tap. There is no audio sample or input logging/storage. Existing bounded
paired developer capture is independent and unchanged.

Browser playback uses scheduled AudioBufferSource nodes, so existing plain HTTP
LAN viewers do not require [AudioWorklet's secure-context-only API](https://developer.mozilla.org/en-US/docs/Web/API/AudioWorklet). It buffers
roughly 40–80 ms, caps scheduled horizon at 150 ms and retains at most four nodes.
Gaps/overflows discard old queued audio and re-prime. Web Audio resamples the
48kHz buffer to the browser device rate. These are application queue bounds;
network and physical-device latency are not guaranteed. Video retains its own
credit/clock and JPEG path; this is not timestamp-synchronized remote play.

## Host validation

- `python test/view_audio/run.py`: monitor exact stereo/wrap/cap/gap/try-lock,
  session wire bytes/credits/stalls/epoch, producer/consumer SMP, actual remote
  auth dispatcher, and Node tests of the actual inline browser player.
- Linux: `CC=gcc TEST_CFLAGS="-fsanitize=address,undefined -fno-sanitize-recover=all"`
  with the same runner. Build `OUT=build/test_audio_viewer bash test/audio/build.sh`
  first, then set `MIXER_OBJECTS=build/test_audio_viewer/enc` to include the real
  mixer/IEC958 comparison: exact post-gain PCM, identical monitor-on/off output.
- Existing audio/encoded/SMP, viewer JPEG/compositing, capture and async-upload
  suites remain relevant. `python tools/embed_view.py --check` checks the page.
- `browser_fixture.py` is loopback-only and sends no audible PCM. The actual
  viewer controls can be exercised with its all-zero test token. Browser
  `browser_offline.js` renders a 960-frame stereo fixture inaudibly using the
  real OfflineAudioContext; no Pi or audio output device is used.

Normal and USE_SMP=2 kernel builds are required. Actual Wi-Fi latency, HDMI audio,
frame deadlines, output-device behavior and combined long-running playback still
need a granted Pi test slot. Host evidence cannot establish those outcomes.
