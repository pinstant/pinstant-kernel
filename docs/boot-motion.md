# Three-second boot timeline

The supplied second GIF is restored offline to full HD. The pre-initialization surface stays dark; the bright first image is presented when timed playback starts.
The monotonic3000ms timeline and generated cue start after audio/renderer setup
and smp_handover, before sysboot_run. The cue uses ordinary OS audio pumping;
unavailable HDMI/allocation failure remains silent without blocking boot.
No legacy chime or progress bar accompanies the clip.

Ticks select sourceframe floor(elapsed/100), capped29, and fade the existing
Pinstant wordmark and tagline under the supplied glowing bolt from2000–3000ms. Late ticks skip frames without extending or
looping the timeline; completion records actual observed elapsed time. The
final lockup stays visible if loading takes longer. Recovery cancels immediately.
The first valid main application commit waits for the deadline, services
watchdog/keyboard/audio/storage/network outside driver locks, then revalidates
its BO layout and releases boot ownership immediately before HVS presentation.
Nested presentation cannot flip during that wait. Home overlays are deferred
while boot owns display; ordinary input resumes when the app becomes visible.
A failed/empty commit never releases ownership. No boot drawing occurs after
release, including saved/restored storage hooks. Panic drawing bypasses suppression.

Boot-only EMMC reads/writes use at most128 sectors per complete command, with
a foreground renderer tick between commands. No FIFO transfer is interrupted;
no NET/input/storage callback is invoked under the FS lock. Core0 cannot render.
Once the clip completes or ownership is released, original transfer bounds
return. Normal safe storage hooks and sysboot drive-wait callbacks also tick.
Debug ring/UART logging continues while debug framebuffer/overlay writes are
suppressed for prepared/active ownership. Start/end/app/recovery events are
RAM-only boot timeline marks, later persisted by the existing shell transition.
The end event reports actual elapsed time, paints, decoded/skipped sourceframes
and maximum decode/render milliseconds (excluding present/vsync wait).

Runtime memory:8294400-byte decoded buffer in cached NOLOAD .fbmem plus1921 horizontal boundaries on the
foreground stack and bounded zstd decoder workspace. Every decompress has exact
fixed output capacity and checked result. Aspect fit keeps source proportions,
with direct native 1080p copy; non-native nearest scaling computes only1921 constant-divisor
boundaries per draw, with no variable division in the screen-pixel inner loop.

Validation: python test/boot_motion_host/run.py; python test/boot_display_host/run.py;
normal build.sh. The host suite compiles production decoder/logo/timeline and
extracts production EMMC/debug guard bodies for deterministic boundary tests.
It verifies every original GIF and restored decoded frame hash, actual C output pixels,
early gate, slow/skipped ticks, permanent ownership release, reentrant gate,
recovery cancellation, absent framebuffer,4:3 fit, silent cue failure, SD chunk
safe points/errors and panic/debug behavior. Audio cue/mixer coverage is in
test/audio/build.sh and test/audio/boot_asset_test.py.

Physical validation remains with the parent: observe SD cold boot, audio onset,
three-second visible clip with a fast dashboard, final hold with slow storage,
Escape recovery, no oldlogo/text flash, and no boot repaint after app frames.
Check boot-motion log elapsed/render/skip counts and actual HDMI/SD behavior;
host timing does not establish real device synchronization or decode cost.
