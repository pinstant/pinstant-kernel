# Performance: overclock ceilings and a run-time clock governor

Status: **approved by the project owner 12-13 and built** (kernel `perf-governor` off `rel-7.1.2`,
dashboard `perf-tab` off `lazy-load-7.1`, SDK `perf-governor` off `lazy-load-sdk`).

the project owner's decisions (12-13):
- **Presets:** the aggressive set: Mild 2000/600/6, High 2100/700/6, Custom up to
  2147/750/6. Stock stays 1800/500/0.
- **The governor is a setting with three levels:**
  - **Off:** the firmware's own throttle only;
  - **Protection:** the default on every console;
  - **Optimal:** Protection, plus lower clocks when nothing is busy.
- **Live data:** extend `pin_sys_info` (option a).

Code map:
- `src/lib/perfgov.h` (pure, host-tested): the limits, the presets, the perf.json
  parse, the governor state machine, the boot-loop decisions.
- `src/lib/bootcfg.h`: `bootcfg_set_perf` / `bootcfg_get_perf`.
- `src/kernel/clockgov.c`: the core-0 chore, firmware calls, load, status and history.
- `src/kernel/perfboot.c`: the files: perf.json, the trial, the crash guard.
- `perf_overlay.c`: the strip text and the graph.
- `abi.c`: the `sys_info` fields.
- Tests:
  - `test/perf_gov_host/run.sh` (65 checks);
  - `test/perf_overlay_host/run.py` (486 checks);
  - the dashboard's `test/ui_host/perf_tour.txt`.

the project owner asked for a Performance tab in the dashboard where you can set overclocks, with
a range and protection, so a console that is struggling or overheating backs off.

## What happens today (7.1.x)

- mkbootdrive writes config.txt with no `arm_freq`, `v3d_freq`/`gpu_freq` or
  `over_voltage`, so the firmware ceilings are stock for the Pi 400: ARM 1800 MHz,
  V3D 500 MHz.
- `kernel.c` asks for the ARM maximum once at boot (`ARM_MAX_CLOCK`). `v3d.c` asks for
  the V3D maximum when the GPU starts. Nothing changes them after that.
- The temperature and `get_throttled` are only logged (`kernel.c` status line).
- The firmware's own thermal throttle still applies: it ramps down from about 80 °C,
  with a hard limit at 85 °C.

## Two layers

| Layer | Where it lives | When it changes | Who sets it |
|---|---|---|---|
| **Ceilings**: the most the firmware allows, plus the voltage | a managed block in `config.txt` | needs a reboot (proved by tryboot first) | the dashboard's preset or custom values, stored in `system/config/perf.json` |
| **Governor range**: min..max per clock, inside the ceiling | `perf.json` (read live) | at once, no reboot | the same tab |

### 1. Ceilings (config.txt managed block)

The block is written by the kernel, never by the dashboard. The dashboard only writes
`system/config/perf.json` through its normal settings store (`ui_store_write`, the
same path as `screensaver.json`). No new ABI is needed for the write.

```
# >>> pinstant perf (managed by the OS: edit in Settings > Performance) >>>
[all]
arm_freq=2000
v3d_freq=600
over_voltage=6
# <<< pinstant perf <<<
```

- **Stock = no block at all.** The block is removed, so a stock console's config.txt is
  byte-identical to today's file.
- **Clocks used on the Pi 4/400:**
  - `arm_freq`;
  - `v3d_freq` only. `gpu_freq` would also move core/HVS, H.264 and ISP, and core
    feeds the display pipe, so the 3D clock is the only one we touch;
  - `over_voltage`.
- The block goes at the end of the file, after its own `[all]`, so a `[pi4]` or other
  section earlier in the file can't swallow it. The first line after the end marker is
  another `[all]`, in case someone adds lines below it.
- **Pure function, host-tested** (`bootcfg_set_perf()` in `src/lib/bootcfg.h`, beside
  the HDMI and pak0 repairs):
  - it replaces the existing block or appends one, and keeps the file's line endings;
  - it never touches a line outside the markers;
  - it is idempotent: the same values give 0, meaning "nothing to change".
- Written with `st_write_atomic` on the healthy-boot repair path
  (`sysboot.c: cfg_repair_frame`), so one write happens per boot.

**Hard limits**, enforced in the kernel (the dashboard only mirrors them; the kernel
clamps whatever `perf.json` says):

| Key | Limit | Why |
|---|---|---|
| `force_turbo` | **never written**; a block that contains it is refused | `force_turbo=1` with `over_voltage>6` sets the Pi 4's warranty OTP bit for good |
| `over_voltage` | 0..6 | above 6 needs force_turbo (see above) |
| `arm_freq` | 1800..2147 | 2147 is the firmware's Pi 4 maximum |
| `v3d_freq` | 500..750 | about 750 is where Pi 4 V3D overclocks stop being stable |
| anything else | not written | the block holds only these three keys |

Values are rounded to 25 MHz steps. Values below stock are not written as ceilings;
the governor's minimum covers "run slower".

### 2. Boot-loop protection (it must be impossible to brick)

New ceilings are never written straight into config.txt. They are proved with the
firmware's one-shot tryboot first.

1. **Save.** The dashboard saves `perf.json` with new ceilings and shows "Reboot to
   apply". On the next healthy boot the kernel notices that `perf.json`'s ceilings
   differ from config.txt's block and starts a *perf trial*:
   - it writes `tryboot.txt` = the current config.txt with the **new** block, and
     `kernel=os/current/kernel8.img` (not os/next);
   - it writes the marker `system/perf.trial` (the ceilings plus a nonce);
   - nothing happens until the player reboots ("Reboot to apply" calls the existing
     `sys_reboot` with the tryboot flag, `sysboot_tryboot()` minus the os/next check).
2. **Trial boot** (firmware tryboot, so it reads tryboot.txt):
   - `sysboot` sees tryboot together with `perf.trial`. This is a **perf trial, not an
     OS update**: no os/next promotion logic runs.
   - Once healthy (the dashboard has been up 30 s, the same `HEALTHY_MS`), the kernel:
     - writes the new block into config.txt (atomic);
     - puts tryboot.txt back to normal (`kernel=os/next/...`, with the same block, so
       OS-update trials run at the same ceilings);
     - deletes `perf.trial` and logs `perf: ceilings <...> proved and applied`.
3. **Trial fails** (a hang, crash, watchdog reset or power cycle before healthy): the
   firmware's tryboot is one-shot, so the next boot is config.txt, which still holds the
   **old** ceilings. The kernel finds `perf.trial` on a normal boot:
   - it marks the trial failed in `perf.json` (`"last_trial": "failed"`) and sets the
     ceilings back to the last good ones;
   - it restores tryboot.txt and deletes the marker;
   - the dashboard shows "Those clocks didn't boot; back to <preset>".
4. **Crash guard after a proved overclock** (stable at boot but crashing in games): the
   boot log already knows how the last boot ended (`klog_prev_info`: panic, hang or
   reset, against a clean reboot).
   - The kernel keeps a small counter in `system/perf.state`. Every boot that runs with
     a non-stock block and follows a crash, hang or reset adds 1. A clean shutdown,
     reboot, or 10 minutes of uptime clears it.
   - At **2** the kernel removes the block on that boot (back to Stock in config.txt,
     the same atomic write), sets `perf.json` to Stock with
     `"reverted": "crashes"`, and logs it. The reboot that follows is stock.
5. **Last resort from a PC:** the key is FAT. Deleting the lines between the markers
   in config.txt gives stock. This goes in the doc and in the tab's help text.

Why this can't brick:
- a ceiling only reaches config.txt after the firmware has booted it once (via tryboot)
  **and** our kernel ran healthy on it for 30 s;
- a ceiling that fails later is removed after two bad boots;
- over_voltage ≤ 6 and no force_turbo mean no OTP bit is ever touched.

### 3. Run-time governor (core 0 chore)

- **Where it runs.** A `perf` step on core 0's chore loop (`chore.c`, docs/smp.md),
  every **500 ms**. On a USE_SMP<2 build it runs from `pump()` and is limited to the
  same rate.
- **Mailbox calls per tick:** `get_temperature`, `get_throttled`, and `set_clock_rate`
  only when a clock changes. A mailbox round trip is ~20-50 µs. The V3D clock id (5) is
  added to `mb.h`.
- **Range.** `perf.json` gives `arm_min..arm_max` and `v3d_min..v3d_max`. They are
  clamped to the firmware's reported min/max (`get_min_clock_rate` /
  `get_max_clock_rate`), so they always sit inside the ceiling. Defaults: `max` = the
  ceiling; `min` = 1200 ARM / 400 V3D.
- **State machine (per tick):**

| Input | Action |
|---|---|
| under-voltage now (bit 0), or firmware throttling (bit 2) or arm capped (bit 1) | drop **both** clocks to `min`, state `PROTECT` |
| temp ≥ **80 °C** | drop to `min`, state `HOT` |
| temp ≥ **75 °C** (`back_off_c`) | step down: ARM −100 MHz, V3D −50 MHz (not below min), state `WARM` |
| temp ≤ **70 °C** (`back_off_c − 5`) for 3 s, and no throttle bits for 3 s | step up: ARM +100, V3D +50 (not above max), state `COOL`/`MAX` |
| between 70 and 75 | hold |

- The 5 °C hysteresis plus 3 s hold stops flip-flopping. Each step waits at least one
  tick.
- **Levels (the project owner):**
  - **Off:** the governor leaves the clocks at the ceiling, and only the firmware
    throttles;
  - **Protection (the default):** the thermal and throttle rules above;
  - **Optimal:** Protection, plus a load rule.
- **The Optimal load rule.** Load is the busiest of cores 1-3 (the game core, the
  system/dashboard core and the worker cores) and the V3D busy share. It uses the same
  counters as the overlay's per-core rows and its GPU %: `smp_idle_ticks`, the
  foreground's display-latch wait counted as idle, and `v3d_perf_counters`. Waiting
  for a GPU fence (`v3d_wait_ticket`, `v3d_wait_idle`) and a program's timed sleep or
  vsync stand-in count as idle too (`smp_idle_since`): before that, the idle
  dashboard read 55-66 % busy, after it ~21 % (12-13). These are measured over each
  250 ms tick with no firmware call.
  - Each clock is decided on its own: the CPU's from the busiest core, the GPU's
    from the V3D. Busy is measured at the clock it is running at.
  - **Busy** (≥ 85 % at the current clock): that clock goes to the maximum **on that
    tick**.
  - **Fits** (busy × clock / minimum ≤ 65 %, i.e. the same work would leave room at
    the minimum) for 3 s: that clock goes to the minimum. At the minimum the same work
    reads ≤ 65 %, well under 85 %, so it doesn't flap.
  - **In between:** it holds what it has.
  - Idle dashboard (Pi 400, stock): busiest core ~21 % and V3D ~50 % (its blur at
    60 fps), so 1200 / 400 MHz.
  - The thermal cap always wins, and with no load signal Optimal acts like Protection.
- **Tick:** 250 ms, with two firmware calls (temperature, get_throttled), plus the two
  two clocks (get_clock_rate) every other tick and a `set_clock_rate` only on a change.
- **Boot-loop protection** is built as described in section 2:
  - a trial is armed on a healthy boot;
  - `pi_reboot` turns it into a tryboot;
  - an OS update's tryboot undoes an armed trial first.
- **Logging.** Every change logs one line:
  `perf: arm 2000->1900 v3d 600->550 (temp 75.4 C, throttled 0x0, WARM)`. The
  sticky bits (16-19) are logged once when they first appear.
- **Ownership.** The boot-time `ARM_MAX_CLOCK` set and v3d.c's max set stay as they
  are. The governor starts at `max` and takes over from its first tick. With
  `perf.json` absent the governor still runs with stock ranges, as protection only,
  backing off at 75 °C (decision below).
- **Forced-hot test hook:** with a developer build only, `perf.json` key
  `"debug_temp_c"` makes the governor use that temperature in place of the sensor
  (logged at every tick). It is used for the console test, then removed from the file.

Host tests (`test/perf/test_governor.c`): the governor is a pure function
`perf_gov_step(state, temp_mC, throttled, now_ms) -> new clocks`. The tests feed it
simulated sequences:
- a slow heat ramp;
- a spike to 82 °C;
- under-voltage;
- a 74/76 oscillation (no flip-flop);
- cool-down step-up timing;
- the range clamp.

### 4. Dashboard: Settings > Performance

This is a new category in Settings, and the only dashboard files touched are Settings
and the new tab code.

- **Preset picker:** Stock / Mild / High / Custom. Picking a preset shows its numbers.
- **Custom:** ARM max, V3D max and over_voltage steppers, limited to the table above.
  The governor ranges (ARM min..max, V3D min..max) and the back-off temperature
  (65-80 °C, default 75) apply live.
- **Live readout,** refreshed at 2 Hz:
  - ARM MHz, V3D MHz and temperature;
  - the throttle flags spelt out ("Under-voltage", "Throttled", "Soft temp limit",
    with "since boot" for the sticky bits);
  - the governor state (MAX / COOL / WARM / HOT / PROTECT).
- **Prompts:**
  - "Reboot to apply" appears when the saved ceilings differ from what is running;
  - after a failed trial or a crash revert, a notice says what happened.
- **perf.json** (written by the dashboard; the kernel reads it, then validates and
  clamps it):

```json
{ "preset": "mild", "arm_freq": 2000, "v3d_freq": 600, "over_voltage": 6,
  "governor": "protection", "back_off_c": 75,
  "arm_min": 1200, "arm_max": 0, "v3d_min": 400, "v3d_max": 0 }
```

- `arm_freq` / `v3d_freq` / `over_voltage` are read for `custom` only; a named preset
  always wins.
- `arm_max` / `v3d_max` 0 = up to the ceiling.
- `governor` is `off`, `protection` (the default) or `optimal`.
- `debug_temp_c` is the forced-temperature test hook, and is logged at every change.

**The kernel never writes perf.json.** It keeps its own state in `system/perf.trial`
(`armed|running a v o`), `system/perf.tryboot.bak` (tryboot.txt as it was before the
trial) and `system/perf.state` (`crashes N` and `bad a v o kind`, where kind 1 = a
failed trial and 2 = reverted for crashes). Ceilings that failed are not tried again
until the choice changes, and `pin_sys_info.perf_flags` tells the dashboard why.

**Live data needs one read path.** Options:
- **(a) Recommended:** extend `struct pin_sys_info`. It is already size-versioned (the
  caller passes `size`, the kernel fills up to it), so appending fields is not a new ABI
  slot and old callers are unaffected. The appended fields: `arm_hz`, `v3d_hz`,
  `temp_mC`, `throttled`, `gov_state`, `arm_ceiling_hz`, `v3d_ceiling_hz`,
  `perf_flags` (trial pending / failed / reverted).
- (b) A new ABI slot `sys_perf(struct pin_perf_status *)`.
- (c) The kernel writes a status file. This is rejected: it means SD writes every
  second.

### 5. FPS overlay (kernel `perf_overlay.c`, docs/performance-overlay.md)

the project owner asked for this addition on 12-13. The overlay reads the governor's state
directly: it is kernel-side, so it needs no ABI and no extra mailbox calls. The
governor keeps a 2 Hz ring of samples (ARM MHz, V3D MHz, temperature, events) that
the overlay draws from.

| Level | Today | Added |
|---|---|---|
| 1 FPS | FPS | nothing (it stays the smallest) |
| 2 FPS and graph | FPS, average, frame-time graph | compact text `62°C 1.8/0.5 GHz` after the average. The strip widens by about 120 px, or the average is dropped when the text is shown |
| 3 Details | temp is already a text row | a **clocks + temperature graph** under the frame-time graph:<br>- ARM MHz and V3D MHz as two lines, scaled from min to ceiling;<br>- °C as a third line, with dashed lines at 75 and 80;<br>- a **marker tick** on the time axis when the governor steps down (amber) or the firmware reports throttling or under-voltage (red);<br>- about 60 px taller |
| 4 Everything | text clocks and power state | the same graph, plus a text row for the governor state and range (`WARM  arm 1200..2000  v3d 400..600`) and the throttle flags |

The graph covers the same time window as the frame-time graph (or the last 60 s at
2 Hz when that is longer), so a frame-time spike lines up with a clock drop above it.
The cost stays within the overlay's budget, at one extra polyline set per redraw.

### 6. Mini-dash Status tab (optional)

One line, read from the same kernel state (no ABI, since the mini-dash is in the
kernel): `CPU 2000 MHz · GPU 600 MHz · 58 °C`, with the governor state when it isn't
MAX.

## Presets (proposed, for approval)

These are for the Pi 400: BCM2711 C0, stock 1800 / 500, with a large passive heat
spreader in the keyboard case.

| Preset | arm_freq | v3d_freq | over_voltage | Notes |
|---|---|---|---|---|
| **Stock** | 1800 | 500 | 0 | no block in config.txt (today's file) |
| **Mild** | 2000 | 600 | 6 | the common, well-reported Pi 400 overclock |
| **High** | 2100 | 700 | 6 | some consoles won't run it: the trial catches that |
| **Custom** | ≤2147 | ≤750 | ≤6 | 2147 often needs over_voltage 8 on a Pi 4 (not allowed), so it may fail its trial |

(the project owner chose these on 12-13; the first proposal was Mild 1900/550/2 and High 2000/600/6.)

Governor defaults for all presets: back off at 75 °C, hard drop at 80 °C, minimums
1200 / 400.

## Console test plan (one slot)

1. Back up config.txt, tryboot.txt and `system/config` byte for byte (sha256).
2. Run `pinctl deploy-os --wait` with the perf kernel (a tryboot; it never
   auto-promotes).
3. Stock: check that the governor logs and that the readout works.
4. Forced hot: `debug_temp_c` 76 → step down, 82 → min, 65 → step back up.
5. Mild, **only with the project owner's yes**: save, reboot to apply, check the trial is proved
   and the block appears.
6. Restore: put config.txt and tryboot.txt back byte for byte and delete `perf.json`.
   Reboot to the previous kernel, then check the sha256 values.
