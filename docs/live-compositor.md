# Live game presentation

Opening the mini-dash over a game or engine transfers controls to the OS.
The game keeps its display mode, workers and cooperative frame loop. The OS
sends PIN_EV_INPUT_FOCUS with value 0 on entry and 1 on return. Existing
games get releases for held controls. Polling returns neutral state while
the OS owns input. Real suspension, quit and safe shutdown keep precedence.
An embedded mini-app shares the foreground through the loader's parked
context and returns to its host at cooperative checkpoints. Very long guest
calls can still delay the game.

Under Settings, Game layout defaults to Behind panel. Beside panel fits
the logical canvas into the area to the left, with a black matte. On a
1920 by 1080 display, the panel is 640 wide and the game occupies 1280 by
720 at (0,180). HVS maps all validated RGB planes with the same transform.
The logical screenshot path uses the same mapping. Unsupported scaler or
line-buffer requirements leave the original layout in place.

## Ownership and costs

* The OS prepares system layers at commit time, after the prior flip settles.
  A normal commit stages the changed overlays for the same flip. The panel
  and toasts read the RGB layers beneath them, including a PLV1 underlay.
  The panel excludes guest windows above it. No effect reads its own output.
* For a 640 by 1080 panel the compositor asks for a 672 by 1080
  rectangle including a left guard band. One opaque, unscaled layer has
  a fast path. For scaled, translucent or overlapping RGB layers the GPU
  composites one draw per layer into the same reduced tile list. A visible
  CPU-only buffer or a GPU failure still needs the CPU panel path. Toast
  and guest cards use the CPU window filter on their small regions.
* A V3D fragment program reads the linear RGB buffer directly using 16
  distributed samples per 8 by 8 block. Two alternating 84 by 135 textures
  allow the CPU to compare the reduced scenes before blurring, including
  when a producer changes buffers without changing the image. A change
  runs a dual-Kawase downsample to 42 by 68 and an upsample with tint,
  brightness limit and a continuous blend at low strengths. The panel
  samples that texture directly. Retaining the control batches saves the
  CPU recording work. The GPU still rasterizes them on a changed backdrop.
  The mini-dash reserves 160 KiB extra and allocates no per-frame BOs.
* Backdrop sampling targets two 60 Hz vblanks. A changed PLS2 resolve
  signals a heavy frame. The filter may wait one extra commit, never
  twice in succession, with immediate sampling after an 80 ms gap.
  Controls do not wait for this timer.
* Regenerate the checked-in QPU header with `bash tools/glass/capture.sh`
  using the sibling SDK's Mesa reference environment (see its
  `tools/shaders/fx`). The kernel build does not require Mesa.
* A minimized game still uses [the existing scheduler](live-run.md).
  It must be eligible and Keep games running in the background must be on.
  Simple rectangles use PLV1 for direct scanout. PLS2 writes the game
  into a shell-owned RGBA8 UIF texture. The shell can then use ordinary
  texture transforms, masks and effects. The kernel validates ownership,
  alignment, padded allocation bounds and serial storage, and waits for
  the GPU before returning. Neither program receives the other's buffers.
* The fast path samples a single XRGB plane with bilinear filtering. The
  general path composites RGB layers and supports nearest sampling. A
  separate alpha pass rounds corners. Two texture names alternate so the
  previous texture remains usable if the game has no new frame. The GPU
  fence frees the producer to run during the front flip wait unless a
  direct plane is still queued or scanning. Decoder-only YUV is excluded.
  Test changes with test/compositor_host, test/hvs_view_host, test/mdg,
  test/sysui and the dashboard live_run_tour.

## Pi 400 checks, 13 December 2026

The trial used kernel af059e5, SDK b5d2763 and dashboard 31b95e1.
The recovery UI was built with the matching OS 7 fallback dashboard.
The separate shell package was installed on a normal boot before tryboot.
No test kernel was promoted.

Bay Driver on its moving title screen produced 59.9 to 60 reported FPS
with the Settings panel over the running game. The 1280 by 720 source
mapped to (0,180) beside the panel in the layout test. A volume toast
showed glass over gameplay. Guides shared the foreground with the game
at about 20 reported FPS. Holding Home returned to a moving HVS card.
Opening the details page switched to a 960 by 540 PLS1 surface, and the
game's frame counter continued advancing with Settings over that page.
Game throughput there was about 7 to 9 FPS, slower than the dashboard.
Closing the panel, resuming and quitting returned to the dashboard.

### Repeat with cached scanlines, packed weights and V3D utile writes

Kernel 7b0ebeb, SDK 731a649 and dashboard 31b95e1 ran the same Bay Driver
title screen. With Balanced effects, glass blur 20 and Smoke verified,
the 960 by 540 preview produced 123 frames in 8.222 seconds (15.0 FPS)
on the details page and 89 in 8.248 seconds (10.8 FPS) with Settings
open. The dashboard reported 30.3 and 24.5 FPS at the ends of those
intervals. Preview rates use the live frame and time counters from
`pinctl perf --json`. These samples describe the title screen only.

A separate run with Simple glass and Outline gave 14.9 preview FPS in
both views. Check the saved theme before measuring and wait for
`system/config/fx_trial` to clear before rebooting. Restarting during the
initial effects check can cause the dashboard to select Simple glass.

The host test compares the packed 8-bit weight filter to the general
alpha path, allowing one colour level of rounding per axis and requiring
exact alpha. The SDK test compares packed UIF and UIF-XOR writes with
single-pixel updates, including partial rectangles.

### V3D mini-dash glass, Pi 400

With the same SDK, dashboard, theme and Bay Driver title screen, the
shader and retained batches alone reached 12.09 and 12.01 preview FPS.
Deferring the filter on upload frames gave the following results. The
dashboard rate is the reported value at the end of each interval.

| View | Game frames | Elapsed (s) | Game FPS | Dashboard FPS |
| --- | ---: | ---: | ---: | ---: |
| Details | 94 | 6.263 | 15.01 | 30.3 |
| Details with Settings | 124 | 8.298 | 14.94 | 29.9 |
| Same after changing focus | 141 | 9.373 | 15.04 | 29.6 |

The panel logged 495 changed backdrops, one unchanged sample and 494
batch replays. Focus moved and the game kept advancing. Settings directly
over the scaled full-screen game used the fallback and reported 59.9 to
60 FPS. Neither trial was promoted.

### PLS2 direct GPU textures and layered glass, Pi 400

The Bay Driver title screen used Balanced effects, Smoke and blur 20.
The shell resolved a 960 by 540 texture from the 1280 by 720 game.
The measurements use the same counters as above.

| View | Game frames | Elapsed (s) | Game FPS | Dashboard FPS |
| --- | ---: | ---: | ---: | ---: |
| Details | 212 | 7.247 | 29.25 | 30.0 |
| Details with Settings | 247 | 8.242 | 29.97 | 29.9 |
| Same after changing focus | 186 | 6.253 | 29.75 | 29.5 |

The log confirmed both direct V3D preview and dual-filter glass. Settings
over the scaled full-screen game reported 59.9 FPS and 430 GPU backdrop
updates with 429 batch replays. The GPU reported zero MMU faults.
Resuming and quitting worked. The small direct-scanout Home card remains
a separate case. It produced 59 frames over 4.414 s (13.37 FPS) at 407 by
229. The game kept rendering at 1280 by 720 and the scheduler selected
a divisor of two. These figures describe a single title screen.
