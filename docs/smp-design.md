# SMP: the OS on core 0, the game on cores 1 to 3

Historical design document; see [current build defaults and implementation](smp.md).

Status at proposal: **design agreed** (the user accepted all six proposals, see "Decisions"); **stage 1 in
progress** behind `USE_SMP` (default off until proven on hardware, then always on). Nothing here is built yet, except the frame-time measurement
in `/v1/perf` (see "Measuring first"). Owner of the design: 🟥F, with 🟧E (boot, MMU, ABI,
the planned network core). GPL-2.0 (this project).

## What the user asked for

Asked whether background ticks may cost a busy game a late frame, the user said: "what games
are that busy? sounds like we need to optimise. could the os run on one core, micro apps share
that core, and apps get access to the three others?"

So:

- **Core 0** runs the OS: the network stack (Ethernet and Wi-Fi/SDIO polling), the system-key
  write queue and flush, the toasts, the mini-dash and the HVS compositing, input, the
  watchdog, an app watcher, and every microapp background tick.
- **Cores 1 to 3** belong to the foreground game or app: its main thread on core 1, and SDK
  worker jobs on cores 2 and 3.

Until this lands, the single-core rule stays as it is: the game's frame always comes first, and
a background tick that doesn't fit before the vblank waits ("starves").

## Today (single core)

- Core 0 runs everything at EL2, with the MMU on, IRQs masked (except inside background-tick
  slices), and no scheduler. Cores 1 to 3 sit in the firmware's spin table: `boot.S` sends a
  stray non-zero core to `.Lspin`.
- A program runs on its own context (`ctx_switch`). The OS only gets the CPU at the program's
  **pause points**: `display_commit` / `wait_vsync` (`show_planes`), `sys_yield`, `event_poll`
  and `time_sleep_us`. At each one, `pump()` in `abi.c` does the OS's work:
  - feeds the watchdog and polls USB input (`poll_input`, xHCI);
  - `storage_poll`, `audio_pump` (the kernel mixer tops up the HDMI ring 32 ms ahead; since 2026-12-05 a 2 ms timer interrupt (CNTV, PPI 27) refills it, so frame-loop gaps no longer starve it; 100 ms if that timer is off);
  - `netabi_pump` (lwIP), `sysdrive_kernel_frame` (system-key write queue), `appmgr_frame`,
    `sysboot_frame`;
  - Wi-Fi only for shells;
  - the mini-dash, screensaver, modal and micro guests, toasts and background ticks
    (`scrsave_frame` → `guest_frame`, `bgsched_present`).
- ABI calls are direct function calls on the same core. Nothing is shared between cores, so
  there are no locks.

The consequences:

- every millisecond the OS spends is a millisecond out of the game's frame;
- a game that stops calling pause points (a hang, a long load) also stops the network, input,
  audio top-up and the watchdog feed, and Home can't reach it;
- three of the four Cortex-A72 cores do nothing.

## Target

| Core | Runs | Never runs |
|---|---|---|
| 0 | the OS loop: input, network, Wi-Fi, storage and the system key, audio mixing, HVS composition (toasts, mini-dash, debug log, guest layer), app manager jobs, the watchdog, microapp background ticks (time-sliced), the remote tools | game code |
| 1 | the foreground program's main context: the game, the dashboard (a shell is a foreground app too), a modal app, a microapp's UI | OS polling |
| 2, 3 | SDK worker jobs of the foreground program | the OS, other programs |

What the user gets:

- background ticks never touch the game's cores, so there is no 2 ms-per-10-frames trade-off;
- the game loses the `pump()` cost (measure it, see below);
- the console stays responsive (Home, the remote tools, the network) while a game hangs or
  loads;
- heavy ports (emulators, Quake) can use two more cores.

## The parts to work out

### 1. Starting cores 1 to 3

- The Pi 4 firmware's `armstub8` leaves cores 1 to 3 in a WFE loop, each polling its
  release address (spin table; the device tree's `cpu-release-addr`, `0xE0`/`0xE8`/`0xF0` for
  cores 1/2/3 on the standard stub). Core 0 writes the entry address there, does `dsb sy`,
  then `sev`. Read the addresses from the device tree, which `sysboot.c` already parses at
  boot, rather than hard-coding them.
- They arrive at EL2, like core 0. A new `_start_secondary` in `boot.S` does what core 0 does
  for itself:
  - per-core stack (16 KB each, in `.bss`);
  - FP/SIMD (`CPTR_EL2`);
  - `VBAR_EL2` (the same vectors: the access-flag fault handler and the tick IRQ work per
    core);
  - then `mmu_enable_secondary()`: the **same** `TTBR0_EL2`, `MAIR`, `TCR` and `SCTLR` as core
    0. The page tables are shared in memory; the registers are per core.
- `CPUECTLR_EL1.SMPEN` must be set before caches and the MMU on each core. The stock armstub
  sets it; check it on hardware, and set it ourselves if the stub doesn't.
- Per-core state:
  - the global `cur` becomes per core (`TPIDR_EL2` → a `struct cpu`);
  - the kernel heap (`malloc`) stays **core 0 only**;
  - worker cores never allocate kernel memory.

### 2. MMU, caches and TLBs

- Coherency: normal write-back memory is already inner-shareable (`BLK()` sets ISH), and the
  four A72s are one coherent cluster, so shared data structures need barriers, not cache
  maintenance. The non-cacheable `.dma` and `.gpumem` regions behave as they do today.
- TLB maintenance must broadcast:
  - `mmu_track_reset` and the MMU set-up use `tlbi alle2` (local only), and must become
    `tlbi alle2is`;
  - the access-flag fault handler for the game slot runs on core 1 now; it only sets AF, so
    a broadcast isn't needed there.
- Instruction cache: when the loader writes an ELF on core 0 that core 1 will run, use
  `ic ialluis` after the `dc cvau` clean (inner-shareable).
- Program slots: every core sees the same identity map. Isolation between programs stays what
  it is today (none in hardware); that is unchanged by SMP.

### 3. Interrupts (GIC-400)

- Today no device interrupt is used; everything is polled. Keep that for stage 2: core 0's
  loop polls as `pump()` does now, but continuously, not just at pause points.
- Routing rules for later:
  - every SPI (device interrupt) targets core 0 (`GICD_ITARGETSR` = 0x01);
  - PPIs are per core by nature, which keeps each core's timer private;
  - the GIC CPU interface is initialised on each core (`GICC_CTLR`, `GICC_PMR`).
- **SGIs** (software-generated interrupts, `GICD_SGIR`) are the cross-core doorbell:
  - core 1 → core 0: "a ring has work", so core 0 can sleep in WFI when idle;
  - core 0 → core 1: "stop now" (force-quit a hung game, or a Home press when the game
    doesn't reach a pause point; see 5).
- The background-tick timer (CNTHP, PPI 26, `bgsched.c`) stays on core 0 for time-slicing the
  ticks.

### 4. Cross-core calls: what runs where

The ABI table stays the same for programs. What changes is how each entry is served when the
caller is on core 1. Three kinds:

| Kind | Entries (examples) | How |
|---|---|---|
| **Local** (no shared state, run on the caller's core) | `time_us`, `time_utc`, cache maintenance, `mem_region`, `sys_random`, `sys_info`, `input_keys` / `pad_state` (read a snapshot), V3D job submit and wait (the foreground owns the GPU) | a direct call, as today |
| **Ring, non-blocking** (hot paths) | `display_commit` / `wait_vsync`, `event_poll`, audio streams, `net_send` / `net_recv` / `net_udp_*`, `sys_log`, badges, toasts | single-producer single-consumer rings in shared memory; the game never waits for core 0 |
| **Call, blocking** (cold paths) | files (FatFs is not re-entrant), `app_launch`, storage management, suspend, `net_tcp_connect` / resolve start, the shell's privileged calls | a request message to core 0 plus an SGI; the caller WFEs until the reply; fine for loading screens and menus |

Ring details:

- One 64-byte cache line per slot. Head and tail live in separate cache lines, written by one
  side each. `stlr`/`ldar` (release/acquire) and no locks: the A72 is ARMv8.0, without LSE
  atomics, and SPSC rings don't need them.
- **Events:** the program's event queue (`evq`) becomes a core 0 → core 1 SPSC ring. Core 0
  polls input continuously, so `event_poll` is a ring read with no USB work on the game's
  core.
- **Present:** `display_commit` posts `{plane list, buffer}` into a one-slot "latest wins"
  mailbox. Core 0's compositor builds the display list at the next vblank, together with its
  own overlays (toasts, mini-dash, debug log, guest layer). It flips, then publishes `flip_seq`
  and the latch time.
  - `wait_vsync` on core 1 waits on `flip_seq` (WFE; core 0 does SEV after a flip).
  - Present latency is unchanged: the buffer is shown at the same vblank as today if posted
    before it.
  - The HVS has one owner (core 0), so no lock on the display list.
- **Network:** each socket gets a TX ring and an RX ring (a few KB each) in shared memory.
  - `net_send` copies into the TX ring and returns what fit, like lwIP's send buffer today.
  - `net_recv` reads from the RX ring.
  - The copy is one `memcpy` on the game's core; lwIP runs only on core 0. Calls never block.
    `net_send_space` and `net_recv_avail` read the ring counters.
- **Audio:** the mixer moves to core 0 (see 6). Game streams are already queues (`AUDIO_STREAM_FRAMES`):
  they become SPSC rings the game writes into directly (zero-copy, non-blocking).
- **Log:** `sys_log` writes into a per-core log ring; core 0 drains it into `klog`.

### 5. Pausing, the mini-dash, suspend, and hung games

- Pausing stays cooperative, as today. Core 0 sees Home and sets `pause_req` for core 1. At the
  next pause point, core 1 parks in WFE instead of returning, and core 0 runs the mini-dash.
  Core 0 also keeps the network, audio (muted) and ticks running, which `pump()` does in its
  pause loop today.
- A microapp's UI over the mini-dash runs on core 1 as a nested context, exactly like now: the
  game's context is frozen on the same core. Its background instance stays on core 0.
- **Hung game:** if core 1 doesn't reach a pause point within, say, 2 s of a Home press, core 0
  sends an SGI. Core 1's IRQ handler saves the game's registers (the frame `bg_irq_entry`
  already builds) and switches to its kernel context, so Home works and offers Quit. This
  can't be done today, because the hung core is the OS core.
- **Suspend:** core 1 is parked at a pause point (or stopped by the SGI); core 0 writes the
  snapshot as today.
- **Watchdog:** fed by core 0. Core 1 has a heartbeat counter that core 0 checks, so core 0 can
  tell "the game is slow" from "the game is stuck".

### 6. Where audio mixing lives

**Core 0.** The mixer has two jobs:
- top up the HDMI ring (32 ms ahead today, timer-refilled every 2 ms);
- mix the streams.

On core 0 it can run every 1 to 2 ms, which allows a much shorter lead (lower latency) and no
glitch when a game frame runs long. Games write PCM into their stream rings and are never
blocked. The cost is about 2 ms of core 0 per 10 ms of audio at most (16 voices, linear
resampling).

### 7. Microapp background ticks on core 0

- Core 0's loop becomes a small time-slicer:
  - OS services first, every millisecond: input, network, audio, system key;
  - then microapp ticks, in slices preempted by the CNTHP timer (`bgsched.c` keeps the
    mechanism: preempt in app code, defer in kernel code, park on repeated overruns).
- The "once every 10 frames, 2 ms" rule becomes a **core 0 duty cycle**: for example, ticks
  together get at most 50 % of core 0, with one slice per app per frame and the rest to
  whoever asks. The headroom rule disappears: ticks no longer share the game's core, and there
  is no starving.
- Loading stays as now (resident slots, loaded at dashboard idle).

### 8. Workers for cores 2 and 3: a job API (ABI proposal for 🟧E)

Games have no threads today, and the console has no preemptive scheduler, so the smallest
useful thing is **jobs**: run a function over an index range on the worker cores, then wait.
No locks are needed in the kernel, and nothing runs on a worker core unless the foreground
asked for it.

```c
/* rc9 proposal */
int  (*job_workers)(void);                               /* worker cores available (0, 1 or 2) */
int  (*job_run)(void (*fn)(void *arg, uint32_t i), void *arg,
                uint32_t count, uint32_t flags);         /* starts fn(arg, 0..count-1) spread over
                                                            the workers AND the caller; returns a
                                                            handle */
int  (*job_wait)(int handle);                            /* the caller helps until all are done */
```

- Worker code may only use the **local** ABI entries (time, cache maintenance, log). Anything
  else returns `PIN_E_ACCES`, because a job must not block on core 0.
- The SDK wraps it: `pin_parallel_for`, and a small task graph for engines. Atomics in libpin
  are LDXR/STXR (outline atomics off; the A72 has no LSE).
- Suspend and Home: the kernel waits for running jobs to finish at the next pause point.
  Pause points only exist on the main core, so a job is never frozen half-way.
- Real threads (`pthread`-like, preemptive) are possible later if ports need them. Jobs cover
  emulators (CPU on core 1, PPU/APU on a worker), Quake's surface caching, and audio decoding.

### 9. The network core

🟧E plans a dedicated network core. In this design the network is core 0's main job. If one
core isn't enough (Wi-Fi SDIO polling plus TCP at full rate plus ticks), the split becomes:

- core 0: the OS without the network;
- core 3: the network;
- core 2: the only worker.

The ring interfaces in 4 are the same either way. Decide after measuring core 0's load in
stage 2.

## Staging

1. **Cores 1 to 3 up, idle.**
   - Start them through the spin table into `_start_secondary`, with the MMU on and the same
     tables, a per-core stack and `struct cpu`, then WFE forever.
   - Switch to broadcast TLB ops.
   - Check it: `pinctl perf` and the frame times unchanged, each core reports in (an
     `/v1/perf` `cores` block), temperature at idle unchanged.
   - Owner: 🟧E (boot.S, mmu.c), with 🟥F.
2. **OS on core 0, the foreground on core 1.**
   - **2a, correctness first:** core 1 runs the program; core 0 runs the OS loop (today's
     `pump()` body, continuously). Every ABI call from core 1 takes one **big kernel lock**,
     which core 0 also takes around each pump step. Little code changes, so it is safe to
     land.
   - **2b, the hot paths:** present (the compositor on core 0), events, audio, net, log and
     ticks move to the rings above and leave the lock; cold calls keep it. Measure after
     each: game frame time, core 0 load, input-to-photon latency.
   - The tick scheduler moves to core 0 (7).
3. **The job API** on cores 2 and 3 (8): ABI rc9 with 🟧E, SDK `pin_parallel_for`, and one
   example port using it.
4. **The full dashboard over a running game** (see "Stage 4" below; decided; needs stage 2).

## Stage 4: the full dashboard over a running game (decided)

The user's request: "launch a game and have the dash in the background … go to the dash with the
game still running - and its screen is where the game art would usually be". The decision,
verbatim: "holding home should bring up the dash, the mini dash is the default quick home button
action (it could also have a button to go to dash) - the dash should be the full version when a
game is still running, but the game should be allowed to drop frames in that scenario."

**Depends on stage 2** (the game on core 1, the compositor on core 0). Interim behaviour before
stage 2 (if any) is 🟫G's call.

### The rules

- **Short Home** (or Guide) opens the mini-dash, as now.
- **Holding Home** for `HOME_HOLD_MS` (600 ms, a constant) opens the **full dashboard** over
  the running game. The mini-dash gets a **"Dashboard"** button that does the same.
- **The game keeps running live** in the background:
  - it is shown in the dashboard's hero tile as an HVS-scaled plane;
  - it gets no input and its audio is ducked;
  - **it may drop frames**: while the dashboard is in front, the dashboard has GPU and CPU
    priority and the game runs best-effort.
  - It gets `PIN_EV_BACKGROUNDED`, so it can throttle itself (lower its frame rate, pause its
    simulation) if it likes.
- **Selecting the tile, or holding Home again**, returns to the game full-screen at the next
  vblank. It gets `PIN_EV_FOREGROUNDED`, input and full priority back, and the dashboard
  freezes again.
- A toast on screen keeps its own link (short Home follows it, as now). Holding Home always
  means the dashboard.

### The dashboard stays resident

- Today `loader_shell_session` ends the dashboard when it launches a game and starts it again
  afterwards. Suspend (§6c) keeps a frozen game in RAM while a *new* dashboard runs.
- In stage 4 **the dashboard stays resident** while a game runs: its context is frozen at its
  launch call, like under a screensaver or a modal app. When brought up, it gets
  `PIN_EV_RESUMED` with a new reason, "a game is running" plus the game's id, and carries on
  where it was. No restart.
- **Memory:** both slots already fit, and nothing in the map moves:
  - game: 1 GB at `0x8000_0000`;
  - shell: 704 MB at `0xC000_0000`;
  - the second BO pool arena (256 MB at `0x1C00_0000`, shared by every program) and the shell's BOs (`.gpumem`)
    are separate.

### Cores

- The game keeps **core 1**. The dashboard runs on **core 2** while it is up, so it never waits
  for the game. The game's jobs are limited to core 3 meanwhile.
- Core 0 serves the dashboard's ring calls and compositing first.
- When the game is back in front, the dashboard freezes on core 2, and the game's jobs get
  cores 2 and 3 again.

### The game's screen in the hero tile

- The dashboard places it with a new shell call, e.g. `game_view_place(x, y, w, h, z)`: the
  hero rect, `z` = under or over its own planes, 0 size to hide. This is an ABI proposal for
  🟧E.
- The compositor on core 0 shows the game's **latest posted frame** as an HVS plane scaled into
  that rect. The hardware scales it: no CPU or GPU copy, and it updates whenever the game posts
  a frame.
- Back to full screen is one display-list change, done in one flip at the next vblank.

### GPU

- While the dashboard is in front, **its V3D jobs go first**. Core 0 serialises submission (the
  kernel already owns `v3d_submit_cl`), and the game's jobs run between the dashboard's. If
  the V3D is busy with a long game job, the dashboard's waits for that one job only (no
  preemption inside a job).
- The game's present is not throttled by the kernel. It just gets fewer GPU slots, and drops
  frames if it must.
- 🟪D may still use a lighter render mode while a game is live, to leave the game more. That's
  optional now, since the game is allowed to drop frames.

### Audio

The game's streams are ducked (for example to 25 %, with a 100 ms ramp) while the dashboard is
in front, and restored on return. The mixer is on core 0 (decision 2), so this is one gain per
stream. The dashboard's UI sounds play normally.

### Measuring

- the game's `bg.front` busy time and missed vblanks with the dashboard up and down;
- the dashboard's own frame time while a game runs (it must stay smooth);
- the time from holding Home to the dashboard and from the tile to the game (the next vblank).

### Who does what

- 🟥F:
  - the compositor's scaled game view and `game_view_place`;
  - holding Home (`HOME_HOLD_MS`) and the routing;
  - the priority switch (the V3D submission order, core 0's serving order, job cores);
  - the events, audio ducking and the measurements.
- 🟧E: the loader keeping the shell resident across a launch, starting it on core 2; the new
  events (`PIN_EV_BACKGROUNDED`, `PIN_EV_FOREGROUNDED`, the "game running" resume reason) and
  the ABI.
- 🟪D:
  - the dashboard's resume-in-place;
  - the game in the hero tile, with a "Return to game" action;
  - a "running" state on that game's tile elsewhere;
  - the optional lighter render mode.
- 🟫G: the mini-dash's "Dashboard" button (calls the same path as holding Home); short Home
  unchanged. The interim behaviour before stage 2 is yours.

## Measuring first: which games are heavy?

There are no recorded frame times for Quake, the emulators or the dashboard on the Pi. Doom is
not built into anything yet (`src/doom` is work in progress). The `fps` and `frame_us_max` in
`/v1/perf` measure the time between presents, which a vsynced game holds at 16.7 ms whatever
its load. So `/v1/perf` now also has `bg.front` (console `1b699eb`, `pinctl` SDK `7c5d40d`).
It holds the **CPU time per frame** of the program in front, from the last flip's latch to its
next present:

- average and longest;
- frames at 15 ms or more;
- frames that missed a vblank.

`pinctl perf -w` prints it as `front <id>: busy avg … max … >=15 ms … missed vblank …`.

To measure in my next Pi slot:
- the dashboard;
- Quake;
- the Game Boy and Atari 2600 emulator games;
- Snake / 2048 as a floor.

The results go in a table here. The same numbers show what stage 2 buys: the `pump()` share
of each frame.

| Program | busy avg | busy max | frames >= 15 ms | missed vblanks |
|---|---|---|---|---|
| (to measure) | | | | |

## Decisions (2026-12-05, the user accepted all six proposals)

1. **Display list:** core 0 only. `display_commit` posts to a mailbox; core 0's compositor adds
   toasts, the mini-dash, the debug log and the guest layer.
2. **Audio:** mixing moves to core 0, with a 10 to 20 ms lead instead of 32 ms.
3. **Cores 2 and 3:** a job API first (rc9, with 🟧E); real threads only if a port needs them.
4. **Network:** core 0. It moves to core 3 (one worker left) only if stage 2 measurements show
   core 0 is overloaded.
5. **Stage 2a:** one big kernel lock first, then the rings. **Superseded (2026-12-06, the user approved `docs/smp.md`):** subsystem spinlocks
   (`L_NET` (with Wi-Fi/BT), `L_FS`, `L_USB`, `L_AUD`, plus the leaf locks `L_MBOX`, `L_HEAP`, `L_LOG`, in that order) in place of one
   big lock, so core 0's storage slice can't stall a game's network call.
6. **Hung-game rescue:** yes. Core 0 sends an SGI to core 1 when the game ignores Home for 2 s.
   This is the SMP form of 🟦A's app watcher; see "One interrupt design with the app watcher".

## Stage 1: who writes what (confirmed by 🟧E in ee998c0; 🟧E also writes `gic.c`; wired in 37da946)

Build flag `USE_SMP` (build.sh, default 0). Off, nothing below runs and the image behaves
exactly as today. On, it is proven on hardware, then made always on.

| Piece | File | Owner |
|---|---|---|
| `mmu_enable_secondary()`: the same MAIR/TCR/TTBR0/SCTLR as core 0, on the calling core | `mmu.c` | 🟧E |
| broadcast TLB ops (`tlbi alle2is`) in `mmu_init` / `mmu_track_reset` | `mmu.c` | 🟧E |
| `SMPEN` check (`CPUECTLR_EL1` bit 6) on each core | `mmu.c` (or 🟥F's entry, as 🟧E prefers) | 🟧E |
| secondary entry `smp_secondary_entry`: FP/SIMD, `SCTLR.I`, per-core stack, `VBAR_EL2`, `mmu_enable_secondary()`, then `smp_secondary_main(id)`. In `smp.c` so `boot.S` doesn't change; the `.Lspin` guard stays for stray cores | `smp.c` | 🟥F |
| release: read `cpu-release-addr` for cpus 1 to 3 from the device tree (fallback `0xE0`/`0xE8`/`0xF0`), write the entry, `dc civac` + `dsb sy` + `sev`, wait up to 100 ms for each to report in | `smp.c` | 🟥F |
| `struct cpu` per core (`TPIDR_EL2`): id, alive, heartbeat, WFE count; idle loop = `wfe` | `smp.c` | 🟥F |
| `smp_init()` call before "init done" (after `bgsched_init`) | `kernel.c` (one line) | 🟥F |
| `/v1/perf` `cores` block (alive, heartbeat, wakes) via `bgsched_perf_json`; `pinctl perf` line | `smp.c`, SDK `pinctl.py` | 🟥F |

Proven when, on hardware with `USE_SMP=1`:
- all three cores report in and their heartbeats advance when core 0 sends SEV;
- the front program's frame times (`bg.front`), the network and the system key are
  unchanged;
- a warm reboot and a tryboot still work: the cores must be parked again before
  `pi_reboot`, or the firmware's reset takes them anyway (check it);
- the temperature at idle is unchanged.

## One interrupt design with the app watcher (🟦A) (agreed shape)

🟦A's watcher (`watch.c`/`watch.h`, in progress) is already close to this.
- It ticks at 10 Hz on the EL1 physical timer (CNTP, PPI 30), through the same IRQ entry as the
  background-tick timer (CNTHP, PPI 26, `bgsched.c`).
- IRQs are on only while a watched program runs.
- It is already split for SMP:
  - `watch_check(now, pc)` decides (hung? ask or close);
  - `watch_preempt(frame)` stops the program at the interrupted instruction, resumably (Wait)
    or for a force-close.

**Two timers, one entry (not one multiplexed timer):** CNTHP stays the background-slice timer and
CNTP the watcher's. Each has its own PPI, so neither has to share deadlines. This replaces the
earlier proposal of one multiplexed timer.

| Piece | Owner |
|---|---|
| GIC-400: distributor, per-core CPU interface, SPI routing to core 0, `gic_send_sgi(core, n)`, priorities (`gic.c`) | 🟧E |
| `irq.c`, moved out of `bgsched.c`: the vector entry and its 800-byte frame, `irq_register(id, fn(frame))`, the boot self-test, "IRQs on only while app code of a watched/ticked program runs" | 🟥F |
| `prog_preempt_from_irq(frame, p, why)`: the shared stop. In app code it saves the frame and switches to `p`'s loader context, resumable exactly. Background slices and `watch_preempt` both call it | 🟥F (mechanism) |
| the watcher's policy: limits per kind, loading hints, Wait/Close, the question UI, crash reports, the dashboard's relaunch | 🟦A |
| SMP: core 0 runs `watch_check` against core 1's heartbeat; on a hang it sends SGI 1; core 1's SGI handler calls `watch_preempt`, which calls the shared stop | 🟥F (SGI path), 🟦A (policy) |

Order:
1. 🟦A lands the watcher as is, with its three lines in `bgsched.c` (the include and the PPI 30
   dispatch).
2. 🟥F then moves the entry, frame and dispatch into `irq.c` with `irq_register`, and
   `watch.c` registers PPI 30 there. No behaviour change.
3. Both stops go through `prog_preempt_from_irq`.

To settle with 🟦A: **stopping inside kernel code.**
- Background slices never stop a program in kernel code; they defer 50 us.
- The watcher may close a program stuck inside an ABI call after `kernel_extra_ms`. That is fine
  for a **close** (never a Wait), provided the teardown resets what the call could have held
  half-way: a FatFs operation, an lwIP pcb, the system-key write queue, a V3D job.
- 🟦A: please list which calls can block that long, so the teardown covers them.

## Open questions (answered: see Decisions)

1. **Who owns the display list?** Proposed: core 0 only (the compositor; `display_commit` posts
   to a mailbox). The alternative is that core 1 writes it under a lock, which saves a hop but
   puts toasts and the mini-dash back on the game's core.
2. **Audio mixing on core 0** (proposed) with a shorter lead, say 10 to 20 ms instead of 48 ms:
   lower latency in exchange for depending on core 0 staying responsive.
3. **Jobs vs threads for cores 2 and 3:** jobs first (proposed; no scheduler), threads only if a
   port needs them.
4. **Network core:** core 0 (proposed) unless the stage 2 measurements show it's
   overloaded; then core 3, with one worker.
5. **Stage 2a's big kernel lock** as a stepping stone (proposed), or go straight to the rings
   (more work, but no lock-contention period).
6. **Hung-game rescue** by SGI after 2 s (proposed): needs IRQs unmasked on core 1 while app
   code runs, as background ticks already do on core 0.
