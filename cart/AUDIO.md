# Engine 2.0 cart audio

Use the [SDK mixer](../../sdk/docs/engine-2.md#stereo-effects) for optional
effects. Tidepool v4 is the portable reference. Running the same 120 frames
of the signed cart on all three CPU targets produced matching PCM (26dd20c7).
The mixer feeds 48 kHz stereo to the platform. Physical outputs differ.
This interface covers native carts. GLQuake v3 keeps its own mixer and uses
the SDK stream on both sides. The ARMv7 hardware binding converts
22050 Hz to 48000 Hz. The previous SD provider remains silent until
both the provider and firmware are upgraded.

## PS101

The built-in player connects DL1 to the MT6592 DAC path and MT6323 speaker.
It checks idle state and chip identity before advertising audio. It starts
DMA with zeros, brings up the codec and ramps the amplifier. The first write
synchronizes to the current DMA cursor after game initialization. The mixer
must keep pumping. A stall over 160 ms closes playback to avoid guessing
the cursor wrap. Writes check amplifier fault bits. Closing a cart silences
the ring and restores the route, clocks and amplifier. No GPIO changes.

The sequence is based on this unit's audio.primary.mt6592.so (SHA-256
615d71221bf96b5d29abe8d68e074606a97d5c690dbebc26918cbb54681e4bf5),
including the speaker ramp in AudioMachineDevice::AnalogOpen. Low fixed
gain trials were silent. The full ramp and a 5.12 second melody with a
peak of 1024 were audible. The cart driver divides samples by four and
limits peaks to that tested level. The speaker is mono.

From kernel/ps101 with U01 in Recovery, build and run one probe at a time.
Each runs from RAM. The last two enable the speaker. Keep it away from ears.

```sh
bash handheld/audio-test.sh stream
python -B send.py out/audio-stream.pin --run
bash handheld/audio-test.sh tidepool
python -B send.py out/audio-tidepool.pin --run
bash handheld/audio-test.sh melody
python -B send.py out/audio-melody.pin --run
bash handheld/audio-test.sh speaker
python -B send.py out/audio-speaker.pin --run
```

The two cart tests require the exact local signed Tidepool v4 release.
Stream matched 4095 consecutive loopback pairs. Tidepool verified 23954
nonzero frames in the comparison window with no mismatches. Speaker runs
two 165-frame games and checks for gaps and idle state between runs.
Both runs passed and the operator heard clear effects. The SD update
verified starter F7316DE5 and core 0669AFC4.KRN, retaining 136806F5
as PINBACK.BIN. Recovery U01 remains available. After reboot the operator
confirmed game and sound on the installed dashboard. Wi-Fi controls also
worked during the installed Tidepool session.

## Pi 400

Tidepool v4 produced three distinct effects in the HDMI digital capture
using tools/audio_capture.py. The three-second capture had 144000 input
frames, nonzero output and no reported gaps. The monitor was disconnected,
so physical sound still needs a listening check.

## PC64

The experimental driver is opt-in with PIN_RAVEN_AUDIO=1 when running
uefi/build.sh. It targets the Ryzen 3500U onboard controller 1022:15e3
and Conexant 14f1:1f87, DAC 10 and pin 16 (hex). Radeon HDMI is untouched.
Use pinctl cart --pc audio for diagnostics on the trial build.

An initial silent run consumed 181768 frames. Later RAM trials accepted
4096 frames and the cursor stalled, including with real Tidepool data.
The machine was returned to confirmed USB generation 8. Next test from
a cold power cycle, then compare controller, stream and codec diagnostics
on first and second playback. Keep the default build silent pending
repeatable DMA and a listening check.
