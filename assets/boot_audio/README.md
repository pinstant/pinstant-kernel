# Generated three-second boot cue

The parent generated the source with Stable Audio3 using seed777580914.
The original MP3 is retained on the campaign NAS archive; source identity and
all processing parameters/hashes are in boot-cue.json. No second generation,
PC playback or Pi test was performed by this worker.

The delivered file actually decodes to241999 stereo48k frames (5.041646s),
despite a conflicting10s service metadata value. Waveform/spectrogram inspection
puts the principal low-mid growl and modulated attacks in0–2s, with a natural
decay afterward. The continuous0.000–3.000s window retains that phrase; later
three-second windows remove the opening and mostly retain the tail. Selection
was analytical, not a listening verdict.

boot-cue.s16 is exactly144000 interleaved stereo signed16-bit little-endian
frames at48kHz (576000 bytes), with no runtime decoding or file access. It has
12ms raised-cosine attack and160ms end fades, per-channel DC removal and one
constant gain multiplier. No stretching, pitch shift, compressor or limiter.
Sample peak16383/-6.021dBFS, eight-times oversampled estimated true peak
-5.731dBFS, RMS-20.915dBFS; zero clipped samples and exactly-zero first/last frames.
The exact WAV and original MP3 are preserved on NAS with hashes/metadata.

Recreate offline using FFmpeg, NumPy and SciPy:

    python tools/boot_audio/make_cue.py SOURCE.mp3 --offset 0 --seed 777580914 --out assets/boot_audio

That writes raw PCM, exact WAV and metadata. The committed raw asset is embedded
as aligned read-only data via assembler incbin (ELF and Windows host tests),
avoiding a large C literal. Kernel builds run from the repository root.

boot_audio.h provides audio_boot_cue_ready/start/stop. Ready checks actual audio
hardware plus embedded length; start is idempotent while this cue plays and
returns negative on unavailable/full voices. It uses the existing UI-style
low-latency injection path through a narrow audio_play_now helper. The normal
audio pump/DMA owns subsequent playback; there is no cue tick or allocation.
Start is approximately scheduled with the mixer injection margin, not a
sample-accurate external HDMI timestamp. Already queued output is not rewound.

Stop fades future mixing over5ms and checks the sample pointer before touching
a kernel voice slot. Thus a completed/reused slot cannot stop another UI sound.
The baked tail makes normal completion quiet. The graphics worker owns the
three-second visual gate, removes the old boot-chime call and calls start/stop.
Audio failure must leave that animation running silently, never wait forever.

Host tests exercise the actual audio_play/mixer path: exact frame-for-frame
PCM and completion, safe peak/endpoints, repeat start, stale reused slots,
early-stop fade, full voice slots and immediate injection into an existing DMA
ring. AArch64 compilation covers the asset, cue wrapper and SMP mixer. These
are offline checks, not HDMI listening or hardware synchronization proof.
