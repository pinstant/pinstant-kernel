# Boot animation

`user-boot.gif` is the user-supplied clip (30 coalesced 640x360 frames at
100 ms, 3.000 s; hashes in manifest.json). It is **reference only**: nothing
here is linked into the kernel. The kernel draws the animation in code
(`src/kernel/boot_anim.c`), at 60 fps instead of the GIF's 10:

| time (s)  | what happens (follows the GIF) |
|-----------|--------------------------------|
| 0.0-0.7   | white void; eight pink/violet silk ribbons (plus sheer veils between them) spiral out from the centre and twist |
| 0.9-2.15  | the background drops to near-black on the GIF's measured grey curve; the ribbons turn into hot-pink flames, a white-hot core and halo build |
| 1.6-2.4   | the flames retract into the core; drifting embers |
| 1.85-2.85 | three orbit rings swoosh round the bolt |
| 1.85-2.5  | the brand bolt draws as an outline, fills pink, then white, with a pink glow |
| 2.0-3.0   | a spark burst settles around it; wordmark and tagline fade in (logo.c) |

Each frame is a pure function of its index, so late frames are skipped
straight to the current one and the 3-second PCM cue stays in sync (it does
not loop). The opening ribbons are abstract: each has its own breathing scale
and length and bulges travel out along it, settling to plain silk by 1.0 s.
After 3 s the scene keeps moving until the app's first frame: glow and halo
breathe, sparks ease to a stop and orbit, embers drift, one faint ring
circles, each continuing with the value and speed it had at 3 s. At
hand-over it fades to black over 300 ms in motion, then the app flips.

Who draws: the whole clip runs on core 2 (the game worker core, idle during
boot) with its own clock and its own flips, splitting heavy phases onto core 3
until the dashboard claims it. The foreground (core 1) only loads: its SD
reads stay full size with no paint hooks. Code that later claims core 2 or 3
for good (app worker schedulers, the foreground's hop to core 3) calls
`boot_motion_yield_core()` first; the animation stops using it within a frame.
If core 2 is unavailable, the foreground paints the timeline at SD safe points
(as in 668cfc2) and holds the final frame; the hand-over fade then runs in the
gate. `app-release` logs `anim=core2|core2-yielded|fg`, idle paints and the
longest idle gap.

How it is drawn (CPU only, the GPU may not be up): a 960x540 internal frame
(the GIF's composition at 1.5x), upscaled 2x into the 1080p back buffer.
Ribbons are drawn in polar space only across their own spans, and the screen
pass looks them up through per-pixel radius/angle tables built once at start.
Heavy phases are split over the usable cores (never core 0, never the
foreground's core, never a yielded one); a part that cannot be posted runs
locally.

The only art asset is the bolt: `tools/make_boot_bolt.py` scales
`assets/brand/pinstant-symbol-white.png` to where the GIF resolves its bolt and
writes coverage, glow and rim masks to `src/kernel/boot_bolt.h` (~320 KB).

`python test/boot_motion_host/run.py` builds the production renderer and
timeline on the host, checks timing/ownership/gate/recovery/audio rules,
writes contact sheets and reports the per-frame cost. Add `--video` to also
encode a 60 fps MP4 preview (needs ffmpeg).
