# Performance overlay and OS settings

Status: implemented, host-tested and validated on a Pi 400 on 2026-12-09
(branch `perf-overlay`; see "Hardware validation"). Replaces the developer-only FPS
badge (`dev_fps.c`, the old `docs/developer-fps.md`).

The performance overlay is a small OS-owned panel in a corner of the screen,
over every game, emulator, app and the dashboard. It is available to every
user; developer mode is not needed. Its level and corner are OS settings,
changed in the mini-dash's new **Settings** tab (Home, then LB / RB to
Settings), stored on the system key and applied at once.

No ABI entry, SDK change or app rebuild is involved: v1 stays 151 slots /
1224 bytes and every PTH prefix is unchanged. Apps cannot query or suppress
the overlay.

## Levels

The progression follows the Steam Deck's performance overlay (number only, a
compact strip with the frame-time graph, a panel, a full panel), drawn in
Pinstant's own type and colours.

| Level | Name in Settings | Size at 1080p | Shows |
| --- | --- | --- | --- |
| 0 | Off | none | Nothing. No plane and no work. |
| 1 | FPS | 136 x 38 | Displayed frames per second (what the developer badge showed). |
| 2 | FPS and graph | 420 x 38 | FPS, average frame time, frame-time graph. |
| 3 | Details | 340 x 254 | FPS, frame time (average, min, max), larger graph, CPU, GPU, temperature, GPU memory. |
| 4 | Everything | 340 x 436 | Level 3 with the CPU split per core, GPU phases and job rate, clocks, power state. |

A screen too small for the chosen level gets the largest level that fits.

## Metrics and where they come from

Nothing is estimated or invented: a source with no answer is drawn as `--`.

| Row | Level | Source | Meaning and limits |
| --- | --- | --- | --- |
| FPS | 1+ | `hvs_frame_stats()` | Main-plane frames submitted for display over about one second. The same number as remote status / perf. Overlay-only refreshes are not frames. 0.0 after two seconds without a frame. |
| Frame-time graph, avg / min / max | 2+ | Ring of 128 intervals between **latched** main-plane frames (`perf_frames`, fed by `hvs.c` where it sees the latch) | One 2 px bar per frame, newest on the right; green up to one display frame (16.7 ms), amber up to two, red beyond; the rule marks 16.7 ms. Full scale is two frames, growing to at most 100 ms when a frame was longer. A waiting flip is timed when the latch is seen in the wait loop; a queued flip (`PIN_COMMIT_NOWAIT`) when the next display call notices it, so those intervals carry that observation delay. A gap of more than 1 s, and the gap across a mini-dash pause, is not a frame time and is left out. 128 frames is 2.1 s at 60 fps. |
| CPU main | 3+ | `hvs_vblank_wait_ticks()` | Share of the last second the foreground core was **not** inside the OS's wait-for-latch loop. Time an app spends waiting for the GPU or in its own loops counts as busy. An app that only uses queued flips reads 100 %. |
| CPU system (core 0) | 3+ | `chore_busy_percent()` | Busy share of core 0's chore loop (audio, network, Wi-Fi, Bluetooth, GPU polling) over its last full second. `--` on single-core builds. |
| Core 0 chores, Core 1-3 | 4 | `chore_busy_percent()`; `smp_idle_ticks()` and `spin_fg_core` | One row per core, named by what it does now: **Core 0 chores**; the foreground thread's core as **Core 1 game** or **Core 3 system** (it hops to core 3 for the dashboard, screensaver and apps, back to core 1 for a game); **Core 1 (no game)** while it sits on core 3; **Core 2 / 3 workers** (app worker threads). Cores 1-3 are measured: the share of the last second the core was **not** asleep in WFE with nothing to do (its job loop, the worker scheduler's idle wait), and on the foreground core not in the wait-for-latch loop either. Single-core builds, or a window where the foreground hopped: rows Foreground (= CPU main), Worker 1 and Worker 2 (`appthreads_run_ticks()`: time inside an app worker thread). |
| GPU (observed) % busy | 3+ | `v3d_perf_counters()` (`v3d_phase_stats.h`) | Software-observed phase accounting: time the OS saw the V3D in bin, render, compute or cache-clean phases. It includes the delay before the OS notices a completion. **Not** a hardware timer or a GPU timestamp query. `Off` when the V3D is down. |
| Bin / render / compute | 4 | same | The same observed time per phase, as a share of the second. |
| GPU jobs | 4 | same | Completed control-list and compute jobs per second. |
| GPU memory | 3+ | `v3d_pool_stats()` | Bytes allocated from the GPU buffer pool, of the pool's size (both arenas). Not the game's RAM. |
| Temperature | 3+ | Firmware `GET_TEMPERATURE` | SoC temperature. Amber from 70 C, red from 80 C. |
| Clocks | 4 | Firmware `GET_CLOCK_RATE` (ARM, V3D) | Current rates, each read every two seconds. |
| Power | 4 | Firmware `GET_THROTTLED` | `Under-voltage` or `Throttled` (now, red), `Frequency capped` (now, amber), `Under-voltage earlier` / `Throttled earlier` (since boot, amber), else `OK`. |
| Resolution | 1-3 only while reported; 4 always | PDR1 (`pin_dynres_abi.h`, abi.c `a_dynres_report*`); else `hvs_main_source()`, `hvs_output()` | A game or screensaver at a dynamic resolution (SDK `pin_dynres.h`) reports its scale (percent of its full width) and the size it renders now. Level 1 adds the percentage after the FPS ("60.0 FPS  75%"), level 2 shows "75% res" in place of the average, level 3 adds a row "1440x810 (75%)" (amber below 100 %; the panel grows a row). Level 4 always shows **Resolution** "render -> display" ("1440x810 -> 1920x1080"; without a report, the size of the program's main-plane picture) and **Dynamic**: "75%, min 35%, GPU 81%" (the scale, the lowest in use, the GPU's share of the frame budget the controller saw), "75%, min 35%, CPU-bound" (frames late while the GPU idles: the size is left alone), or "off" (off, or the program does not report). A report is gone when the program reports 0 (off), when a new program starts in the game or screensaver slot, or 3 s after the last one (the SDK reports every 30 frames while on). |

There is no RAM row: the OS has no cheap, truthful figure for a program's
memory use (it knows the size of the region a program was given, not what it
touched).

## Placement

- Corner: top left, top right (default), bottom left, bottom right.
- Inset: 48 px horizontally (2.5 %, the toasts' inset) and 12 px vertically
  at 1080p. The vertical inset is the old badge's: the dashboard draws its
  clock and status icons from 5 % down (y = 54), and the compact levels
  (38 px tall) must end above that row. Found on hardware: at 27 px the FPS
  badge sat on the dashboard's clock. Coordinates are in the OS's
  1920 x 1080 space; the display list maps them into the TV's real mode like
  every other plane.
- Plane order is unchanged: HVS overlay slot 7, above the game, guest windows,
  debug log, mini-dash, toasts and the system-card notice, below the pointer.
- It never covers another OS plane. At every display-list build it reads the
  rectangles of overlay slots 0 to 6 (not the pointer) and steps clear by
  12 px: down (top corners) or up (bottom corners) past a toast, loading card
  or notice; sideways past the full-height mini-dash panel, so the overlay
  stays visible beside the panel while its settings are changed. No room
  inside the safe area: hidden for that build, never pushed off screen. Moving
  costs no repaint.
- Hidden while launch artwork owns the screen (`launch_cover_showing()`): the
  artwork has its logo at the top left, and frame statistics during loading
  mean nothing. It appears with the first game frame.
- Not shown on the firmware-framebuffer fallback (no HVS display list of our
  own, so no overlay planes at all).

### Screenshots

Unchanged from the badge. `hvs_planes()` lists slot 7 after the notice and
before the pointer, so composite captures (`pinctl shot`, the browser viewer)
show the overlay exactly as the screen does. `shot --plane 0` captures the
main plane alone and never contains it.

## Settings

`sys:/system/config/os-settings.json`:

```json
{
  "version": 1,
  "performance_overlay": { "level": "graph", "corner": "top-right" }
}
```

`level`: `off`, `fps`, `graph`, `detail`, `full`. `corner`: `top-left`,
`top-right`, `bottom-left`, `bottom-right`.

- `os_settings.c` holds the parser, the formatter and the live values (single
  atomics: the display path, the mini-dash and core 0 all read them).
- `os_settings_store.c` loads the file once the system key is mounted and
  saves after a change, from the foreground's pause points, at most one look
  per second and never under another subsystem's lock (the pattern of
  `inputdev_store.c`). Writes are atomic (`st_write_atomic`); a failed write
  is retried.
- A file that is not a JSON object is ignored: the defaults apply until the
  user next chooses, and that choice replaces the file. An unknown or
  wrong-typed member keeps its default. A choice made before the key mounts
  wins over the file.
- A change applies at the next display-list build (the mini-dash refreshes the
  display when its panel changes, so the result shows behind the open panel).

### The Settings tab

Kernel-owned, last in the mini-dash strip: Game, (the app's contextual tab),
Apps, Status, Devices, Settings. It is reachable over any game, app or the
dashboard. Rows are ordinary mini-dash rows; A opens the same choice picker
contextual tabs use, and choosing applies at once and keeps the panel open.
Nothing on the tab can quit, suspend or resume the program underneath.

When an app's contextual tab is in the strip, Settings is drawn as the gear
icon and the built-in tabs close up before the app's title is clamped, so a
title that fitted before still fits.

Adding an OS setting: a field in `struct os_settings`, its key in
`os_settings_parse` / `os_settings_format`, and one row in
`sysui_settings.c`'s table (label, `A|B|C` choices, get, set).

`pinctl ui overlay.settings` (debug navigation) opens the tab directly.
`sys_open_page` still accepts only Home and Wi-Fi.

The dashboard's own Settings screen does not show these rows. That would need
new entries in the shell contract (`pin_shell.h`, shared by the SDK, the
kernel and the dashboard) and a dashboard release; the mini-dash opens over
the dashboard too, so the setting is already reachable there.

## Developer mode

Developer mode is unchanged: its own switch (dashboard Settings, recovery),
its own file (`system/remote.json`), the same rules (`src/net/devmode.c`). It
still decides whether the remote tools service runs. The overlay does not
need it, and nothing in the overlay or its settings can turn it on, off, or
touch remote access.

What changed is that the FPS badge is no longer a side effect of developer
mode. There was never a separate badge preference to migrate; the badge was
simply on whenever developer mode was. To keep that for consoles that rely on
it:

- While **no** overlay choice is stored, effective developer mode supplies the
  default level: FPS at the top right when it is on, Off when it is not.
  This is exactly what those consoles showed before, apart from the inset
  (the badge used to sit 16 px from the side; it is now 48).
- The first choice in the Settings tab is stored, and from then on developer
  mode has no influence: the overlay can be Off with developer mode on, or at
  any level with it off.

The only link is one call in one direction: `remote.c` tells `os_settings`
what effective developer mode is (`os_settings_devmode_hint`). It is never
written to the settings file and never read back. `test/perf_overlay_host`
checks both the behaviour and that the sources keep it that way.

## Cost

The overlay is a separate HVS plane; the HVS blends it during scanout. It
never flips the display, never refreshes it, never submits a GPU job and
never allocates. Two static buffers (593 KB each, the largest level)
alternate so a buffer being scanned out is never painted.

Per display-list build (one per presented frame; these happen anyway):

| Level | Every build | Every latched frame | Repaint, at most twice a second | Core 0 |
| --- | --- | --- | --- | --- |
| Off | Two atomic loads and a return. No clock read. | Nothing. | Never. | One atomic load per chore pass. |
| 1 | Level, launch-cover and screen-size checks, two counter reads, six rectangle reads and the placement arithmetic. | Nothing (no ring). | 20.7 KB: fill, text, alpha pass, cache clean. | As Off. |
| 2 | As 1. | One division and one ring store. | 63.8 KB, plus 94 bars. | As Off. |
| 3 | As 1. | As 2. | 345 KB, plus a seqlock read of the sample. | One step per 250 ms: counters (one `L_GPU` hold for a snapshot), temperature, throttle state; so at most two firmware mailbox calls a second, never two in one pass. |
| 4 | As 1. | As 2. | 593 KB. | As 3, plus one clock read per second in the fourth step. |

Repaint time measured on the Pi 400 (Cortex-A72 at 1.8 GHz; paint,
statistics and cache clean, read from `GET /v1/perf` `overlay.paint_us`):

| Level | Typical | Longest seen |
| --- | --- | --- |
| 1 | 22 - 30 us | 33 us |
| 2 | 72 - 98 us | 137 us |
| 3 | 420 - 440 us | 476 us |
| 4 | 760 - 840 us | 1276 us |

That lands on one frame in every half second: under 0.2 % of the foreground
core at level 4. Over the dashboard at 60 fps, 24 s at level 4 and 24 s at
Off gave the same frame count and the same number of long frames. In vkQuake
(fixed workload, one launch, five 120-frame windows per reading) Off read
17.48, 17.55 and 17.22 fps, level 2 read 17.37 and level 4 read 17.21 and
17.11: about 1.4 % lower at level 4, inside the spread between Off readings.

The slow sources never run on the foreground core in the default (SMP)
build: they are a step of core 0's chore loop. Firmware calls hold `L_MBOX`
with interrupts masked on core 0 for the length of the exchange; that can
delay a V3D interrupt on that core by the same time, at most twice a second,
at levels 3 and 4 only. Single-core kernels (`USE_SMP` below 2) have no chore
core, so the display path makes the same 250 ms steps.

The two always-on additions are small: `flip_to()` reads the counter once
more per flip to total the wait time, and the worker scheduler reads it twice
per thread switch.

## Tests

```sh
python3 test/perf_overlay_host/run.py                  # overlay, settings, files, developer mode
python3 test/perf_overlay_host/run.py --previews DIR   # plus PNG previews, 1920x1080
python3 test/perf_overlay_host/run.py --bench          # plus host paint timing
python3 test/run_context_tab_ui.py                     # mini-dash pages, including the Settings tab
python3 test/capture_host/run.py                       # screenshot plane order
```

`test/perf_overlay_host` compiles the production `perf_overlay.c`,
`os_settings.c`, `os_settings_store.c` and the mini-dash drawing kit, with a
fake HVS, clock, system key and slow sources that count every call. It
covers: off means no plane and no work; use with developer mode off; every
level in every corner inside the safe area; the 2 Hz bound and alternating
buffers; ring wrap, clamping and ordering; the staged slow sources and their
rates; dashes for missing values; stepping past toasts, the notice and the
mini-dash; launch artwork; small screens; save, reload, defaults and corrupt
files; and that developer mode and the overlay do not affect each other.

## Hardware validation

Done on 2026-12-09 by remote control (`pinctl`): the developer-mode default,
the Settings tab, every level in every corner over the dashboard, a software
game and vkQuake, persistence across a reboot, launch artwork, composite and
main-plane screenshots, the cost above, and level 4 against `pinctl perf
--json` (FPS, GPU busy and phases, jobs, pool, clocks, temperature and core 0
agreed). Not done, because they need hands on the console: turning developer
mode off (it would end the remote session), a toast in the overlay's corner
while a game runs, and the system-card notice.

The steps, for a repeat:

1. Deploy the `perf-overlay` kernel with `pinctl deploy-os ... --wait`
   (tryboot, not `--direct`) and confirm the running build.
2. With developer mode on and no `os-settings.json`: the FPS badge shows at
   the top right as before.
3. Home, RB to Settings. Step through all five levels and four corners over
   the dashboard, a software-rendered game, an emulator and a native Vulkan
   game. Each change should show at once beside the open panel.
4. Reboot: the choice persists. Check `sys:/system/config/os-settings.json`.
5. Turn developer mode off in the dashboard: the overlay stays as chosen and
   the remote service stops. Turn the overlay off and on again: developer
   mode and pairing are unchanged.
6. Post a toast in the overlay's corner, open a loading game, pull the system
   card: the overlay steps aside or hides, and returns.
7. `pinctl shot` shows the overlay; `shot --plane 0 --scale 1` does not.
8. Cost: same-ELF A/B of the fixed vkQuake workload at Off, 2 and 4
   (`VQPERF` windows, as `docs/VULKAN-HANDOVER.md` describes), and a 60 fps
   title for missed vblanks at level 4. Compare level 4's numbers with
   `pinctl perf --json` (`gpu.observed_us`, `chore.busy_pct`, temperature).
