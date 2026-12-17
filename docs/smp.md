# SMP stage 2: system chores on core 0

## Current build default (2026-12-07)

`./build.sh` now selects `USE_SMP=2`, `SMP_CHORES=71`, `USE_BT=1` and
`SPIN_CHECK`. The foreground runs on core 1; audio, network, Wi-Fi and Bluetooth
run on core 0. This is the hardware-tested split used for the successful assigned
PS4/Fixel and recovery checks. Storage, boot/RNG and watchdog chores are not
moved by this mask. Optional native app threads remain off unless explicitly
requested with `EXTRA_CFLAGS=-DUSE_APP_THREADS=1`.

Explicit fallback/configuration remains available:

```sh
USE_SMP=0 ./build.sh                         # single-core diagnosis
SMP_CHORES=1 USE_BT=0 ./build.sh             # only audio chore, Bluetooth off
SPIN_CHECK=0 ./build.sh                      # omit lock diagnostics
EXTRA_CFLAGS='-DUSE_SMP=0 -DSMP_CHORES=0 -DUSE_BT=0 -USPIN_CHECK' ./build.sh
```

Explicit `EXTRA_CFLAGS` definitions/undefinitions take precedence over defaults
without duplicate macro definitions. `USE_AUDIO=0`, `USE_PADS=0` and the existing
runtime network/Wi-Fi switches retain their behavior. Chore mask bits remain
1 audio, 2 network, 4 Wi-Fi, 8 storage, 16 boot, 32 watchdog, 64 Bluetooth.
Do not enable unproven chore bits as a routine build setting.

The full default retains Quake (`QUAKE=1`) and links below the existing
`0x12000000` (288 MiB) system write-queue boundary. Quake's pak0 firmware load
address remains `0x18000000`; neither linker layout nor card data is changed by
this default. Physical Quake launch with current card data still needs a separate
hardware test. Sections below describe the historical rollout and candidate gates.


Status: **approved by the user (2026-12-06)**, including the subsystem locks, which supersede
decision 5's one big kernel lock. Step 1 (primitives, audit) in progress. Owner: 🟥F.
GPL-2.0-or-later.

The full design and the user's decisions are in `docs/smp-design.md`. This file covers
only stage 2:

- core 0 runs the system chores (Wi-Fi, storage, audio, the net pump and the others listed
  below) in its own loop;
- the foreground (the dashboard, a game, an app) runs on core 1.

The later stages:

- **Stage 3:** the game gets its own cores: core 1 plus jobs on cores 2 and 3.
- **Stage 4:** the live game runs in the dashboard's hero tile.

Stage 1 is done. Cores 1 to 3 come up behind `USE_SMP=1` (37da946), with 🟧E's
`mmu_enable_secondary` and `gic.c`. They boot in 5 µs and then idle.

## Why

Today `pump()` in `abi.c` runs every chore at the game's pause points, so the game's frame pays
for all of them. Measured on the Pi:

- storage: 35 ms steady, 106 ms at boot;
- tryboot promotion: up to 72 ms;
- the pump: gaps of 50 to 580 ms while a game launches;
- Wi-Fi: not serviced at all while a game runs. Shells only, because games couldn't afford it.

After stage 2 a game's pause point does only:

- the input poll;
- Home;
- turning chore results into events;
- the pause/suspend checks.

## The shape

The foreground thread moves to core 1. It keeps the code it has today: the kernel main loop,
`sysboot_run`, the loader, `abi.c`, `sysui`, the compositor and the watcher. Core 0 runs a new
**chore loop** in place of the foreground thread.

There are two ways to split the cores:

- **Chosen:** move the foreground thread to core 1 and keep core 0 for chores. It is less code to
  move than the other way around, matches the agreed "core 0 = OS", and the audio refill timer
  and SPI routing already sit on core 0.
- **Fallback:** keep the foreground on core 0 and put the chores on core 1. That avoids the
  hand-over, but contradicts the agreed core numbering. Use it only if the hand-over (below)
  goes badly.

**Hand-over.** At the end of `kernel_main`'s init (after `smp_init`):

1. Core 0 posts `fg_main` (today's main loop, from `sysboot_run` on) to core 1.
2. Core 1 runs `gic_init_cpu`, enables PPI 26 (background slices) and PPI 30 (watcher) on
   itself, and enters `fg_main` on its own 64 KB stack.
3. Core 0 disables PPIs 26 and 30 on itself, keeps PPI 27 (the audio refill), and enters
   `chore_loop()`.

It sits behind `USE_SMP=2`. 0 and 1 behave as today.

## Which pumps move

| Chore | Today | Stage 2 | Notes |
|---|---|---|---|
| `audio_pump` + the 2 ms refill IRQ (PPI 27) | pump + core 0 IRQ | **core 0** | The IRQ is already on core 0. The pump call leaves core 1. |
| `netabi_pump` / `net_kernel_frame` (GENET RX, lwIP timers, HTTP, remote tools) | pump | **core 0** | lwIP is `NO_SYS=1`: one owner, under `L_NET`. |
| `wifi_kernel_frame`, `bt_kernel_frame` | pump, shells only | **core 0, always** | Games stop costing Wi-Fi, so the link stays up under a game. SDIO (EMMC1) and the BT UART are touched only by core 0. |
| `storage_poll` (install slices), `appmgr_frame` (jobs) | pump, 1.5 ms slice under a game | **core 0** | The slice can grow, since it no longer comes out of a frame. FAT is under `L_FS`. |
| `sysboot_frame` (tryboot promotion), `rng_frame` | pump | **core 0** | |
| watchdog `feed()` | pump | **core 0**, gated on core 1's heartbeat | See "The watcher and suspend". |
| `sysdrive_kernel_frame` (system-key queue, USB MSC) | pump | **core 1, for now** | It shares the xHCI with input. Both move together in 2b (one xHCI owner). |
| `poll_input`, `homekey_frame`, events, `scrsave_frame`, `prog_pause_point` | pump | **core 1** | evq stays single-core (🟧E's file is unchanged). |
| HVS composition (present, toasts, mini-dash, pointer) | core 0 | **core 1, for now** | Moves to core 0 in 2b (decision 1). |
| microapp background ticks (`bgsched`) | core 0 | **core 1, for now** | Moves to core 0 in 2b (decision 7). |

**The core 0 loop:**

- Each pass runs audio, net, Wi-Fi/BT, storage and jobs, then sysboot/RNG. Each step is bounded
  as today.
- Between passes it waits with `wfe`, with the generic-timer event stream on (about 100 µs). An
  SEV from core 1 wakes it at once.
- Per-step maximum times go to `/v1/perf` `cores`, along with core 0's busy %.

## IPC: three channels

All three live in Normal write-back memory. The exclusive monitors need cacheable memory.

### 1. Chore status: core 0 to core 1, no lock

A struct written only by core 0, with a sequence counter per field:

- net flags and their `NET_CHANGED` count;
- the appmgr job result;
- the storage generation and state;
- the Wi-Fi state.

`pump()` on core 1 compares it with the program's last seen copy and pushes the events it pushes
today:

- `PIN_EV_NET_CHANGED`
- `JOB_DONE`
- `CARD_CHANGED`
- `CARD_REMOVED`

The writer publishes with `stlr`, the reader reads with `ldar`. No lock is needed, and event
latency stays at one frame, as today.

### 2. `fg_call`: core 0 to core 1, a 32-slot ring

This is for work that must run on the foreground. Core 0 never runs foreground code itself.
Examples:

- the remote tools' launch, deploy and pointer calls;
- `games_launch` / `games_install_inbox_async`;
- toasts raised by core 0;
- `vinput` injection.

`pump()` drains the ring at every pause point, and the foreground's own idle loop drains it too.

- **Remote HTTP handlers do not wait for the reply.** The request stays pending in the HTTP
  server, which completes it when the reply arrives. If no reply comes within 2 s (the game is
  hung or loading), it answers 503 "busy".
- Read-only peeks stay direct reads. Examples: `hvs_frame_stats`, `storage_info`, and the
  screenshot's `hvs_planes`. A slightly stale value is fine for these.

### 3. `os_call`: core 1 to core 0, a 32-slot ring plus SEV

This is for cold requests that core 0 must carry out:

- Wi-Fi connect/scan (sysui);
- starting an appmgr job;
- the system-key flush;
- reboot.

The caller either fires and forgets (it sees the result through the chore status), or waits with
`wfe` on a reply flag. The sysui Wi-Fi page and `app_launch` waiting on a job already poll.

### Hot ABI calls: under locks for now

Hot ABI calls from the game don't use a channel in stage 2: `net_*` sockets, file calls and audio
streams. They take the subsystem lock and run directly on core 1, as they do today. That is
decision 5, the big lock. The lock-free socket and stream rings are 2b.

## Locking rules

There are four subsystem locks plus three small ones, instead of one big kernel lock. The
user approved this on 2026-12-06; it supersedes decision 5 (one big kernel lock).

**Why not one big lock.** With one lock, core 0 holding it through a storage slice would stall a
game's `net_send` for the whole slice. That is the stall stage 2 is meant to remove.

`L_USB` and `L_MBOX` were added by the step 1 audit (below). After 🟧E's review, Wi-Fi/BT share
`L_NET` (the Wi-Fi netif feeds lwIP and lwIP sends through it, so two locks would invert) and
`L_NET` comes first (see the order). The code is `src/kernel/spin.h`.

| Lock | Guards | Held by |
|---|---|---|
| `L_FS` | `fat.c`, `storage.c`, `appmgr` jobs, `suspend_persist` writes | core 0's storage slice; the file ABI calls; suspend (per chunk) |
| `L_USB` | the xHCI and input-device state (`usbhid`, `gamepad.c`, `sysdrive_disk_*`) | input polling on core 1; FatFs on the USB system drive (under `L_FS`); BT pad reports on core 0 |
| `L_NET` | lwIP, `nsock`, GENET, `netabi`, and the Wi-Fi/BT drivers | core 0's net and Wi-Fi pumps; `net_*` ABI calls; `sysui_wifi` reads (writes go through `os_call`) |
| `L_AUD` | the mixer and streams | the PPI 27 IRQ on core 0; the `audio_*` ABI calls |
| `L_MBOX` | the VideoCore property mailbox's register exchange (each core has its own buffer) | `mbox_call`, from 13 files on both cores |
| `L_LOG` | `klog` / `st_log` / `dbg_log` buffers | everyone, briefly |
| `L_HEAP` | the kernel libc `malloc`/`free` | everyone. 16 files allocate, including `nsock`, `remote`, `wifi` and `storage`. lwIP uses its own pools under `L_NET`. |

**Rules:**

1. **Spinlocks.** They use `ldaxr`/`stlxr` (the A72 is ARMv8.0, with no LSE), wait with `wfe`,
   and release with `stlr` plus `sev`. They live in write-back memory, never NC or Device.
2. **Order.** Always `L_NET` → `L_FS` → `L_USB` → `L_AUD` → `L_MBOX` → `L_HEAP` → `L_LOG`.
   - `L_NET` comes first because network handlers write files: `pinctl put` and deploy in
     `remote.c`, and the HTTP client's downloads (system updates, the store inbox). Wi-Fi also
     reads its firmware from files. **File code must never call the network.**
   - `L_FS` → `L_USB`: FatFs on the USB system drive. `L_FS` → `L_MBOX`: emmc2's 1.8 V switch.
   - Never take two of the subsystem locks together if it can be avoided. `L_MBOX`, `L_HEAP` and
     `L_LOG` are leaves.
3. **IRQ-safe locks.** A lock an IRQ handler takes (`L_AUD`, `L_MBOX`, `L_LOG`, `L_HEAP`) is taken with IRQs masked
   on that core (`lock_irqsave`). Otherwise core 0's audio IRQ could spin on a lock core 0
   already holds.
4. **Bounded holds.**
   - Chore slices hold a lock for at most one bounded step: storage 1.5 ms, net one RX batch.
   - ABI calls hold it for the call only.
   - Nobody waits on the other core while holding a lock.
   - Debug builds log any hold over 2 ms with the lock's name.
5. **Locks and the watcher.**
   - A program stopped by the watcher (`watch_preempt`) never holds a lock: preemption in kernel
     code is deferred, as today.
   - Force-close, which stops a program inside kernel code, releases the locks the program's core
     holds. Each lock records its owner core.
   - Teardown resets what that call held half-way, as on the list 🟦A owes.
6. **Cache maintenance.** DMA and GPU buffers use by-VA maintenance (`dc cvac`/`civac`), never
   set/way. 🟧E's stage 1 rule.
7. **Shared statics.** Statics touched from both cores get a lock or a single writer. A grep pass
   (`cur`, the `ps_*` timers, `st_log` buffers, toast state) is part of the work below.

## Shared-state audit (step 1)

What core 0's chores reach on the foreground's side, and the reverse. Found by listing every
function each core 0 module exports and every caller outside the core 0 set (and the reverse);
`cur`, `evq` and the loader's state are not reached from any core 0 module.

| # | Found | Resolution |
|---|---|---|
| 1 | Chore frame functions are also called from foreground wait loops, not only `pump()`: `wifi_kernel_frame` (`guest.c`, `scrsave.c`, `recovery.c`, `kernel.c`), `net_kernel_frame` (`watch.c`, `recovery.c`, `kernel.c`), `storage_poll` (`games.c`), `audio_pump` (`quake_glue.c`, `recovery.c`, `kernel.c`), `sysboot_frame`, `rng_frame` | One line at the top of each frame function: `if (chore_fg_skip(CH_x)) return;` (`chore.h`). It is a no-op until that chore moves, so each move is one bit in `chore_moved`. The callers don't change. |
| 2 | `storage.c` drives the xHCI through `sysdrive_disk_*` (FatFs on the USB system drive), while input polls the same controller on core 1 | New lock `L_USB` around xHCI work (after `L_FS` in the order). The system-key queue (`sysdrive_kernel_frame`) stays on core 1 until 2b. |
| 3 | `storage.c` calls `games_install_step` / `games_on_mount` / `games_on_unmount`; `appmgr.c` calls `games_find` / `games_rescan` / `games_engine_users`; the dashboard reads the same catalogue on core 1 | The `games.c` catalogue is under `L_FS`. |
| 4 | `appmgr.c` asks `appmgr_app_in_use` (`abi.c`, the program table) before uninstalling or moving | The check and the loader's "now running" mark both hold `L_FS`, so a job can't remove a game that is starting. |
| 5 | `remote.c` calls foreground code: `games_launch`, `pointer_remote`, `vinput_remote_*`, `sysdrive_flush`, `bootimg_*` deploy, `pi_reboot` | All through `fg_call` (reboot through the park path). Read-only peeks stay direct: `hvs_frame_stats`/`hvs_planes`/`hvs_output`, `bgsched_perf_json`, `sysdrive_io_stats`; `klog_read` under `L_LOG`. |
| 6 | `bt_chip.c` (core 0) feeds `gamepad_report` / `gamepad_attach` / `gamepad_detach`; `poll_input` reads pads on core 1 | `gamepad.c`'s state is under `L_USB` (the input lock). |
| 7 | The property mailbox: one shared buffer `mbox[]` filled by callers in 13 files, on both cores (`bt`, `wifi_sdio`, `genet`, `remote`, `sysboot`; `hvs`, `fb`, `v3d`, `usbhid`, `mmu`, `emmc2`) | One buffer per core (`mbox` becomes `mbox_bufs[core]`, so no caller changes) and `L_MBOX` around the register exchange. Hook drafted for 🟧E. |
| 8 | Logging: `st_log` → `dbg_log` → `push` (`lines[]`) → `uart_puts` → `klog_puts` and the console ring; `push` also redraws the debug overlay (HVS) | `L_LOG` in `push` and `uart_puts` (IRQ-safe, and bounded to 100 ms so a core that hung holding it can't stop the log or a panic report). Core 0 never draws: the next foreground log line shows it. Hooks drafted for 🟧E. |
| 9 | The kernel libc heap: `malloc`/`free` from 16 files on both cores | `L_HEAP` through weak `libc_heap_lock`/`_unlock` in `stdlib.c` (strong ones in `spin.c`). Hook drafted. lwIP's pools are under `L_NET` (`MEM_LIBC_MALLOC 0`). |
| 10 | Audio: UI sounds (`uisnd`, raised by sysui on core 1) and `audio_stream_*` (ABI) are mixed on core 0 | `L_AUD`, IRQ-safe; it replaces `AUDIO_LOCK`'s DAIF-only mask. |
| 11 | Wi-Fi: `sysui_wifi.c` calls `wifi_join`/`leave`/`scan_start`/`set_*` and `wifi_store_*` directly | Writes go through `os_call`; reads (`wifi_status`, `wifi_scan_get`) under `L_NET`; `wifi_store_*` writes files under `L_FS` (NET before FS). |
| 12 | Network: 21 `netabi_*` ABI entries in `abi.c`; `net_status` / `net_ip_str` from sysui and scrsave | `L_NET`; the status reads may use the chore status instead. |
| 13 | `pi_watchdog_arm` is called directly by long operations in `storage.c`, `net_kernel.c`, `sysupdate.c` and `sysboot.c` | Fine on core 0. Once `CH_WDOG` moves, the foreground's feeds become heartbeats (`chore_fg_beat`). |

## The watcher and suspend

**Watcher (🟦A's `watch.c`, unchanged policy).**

- Its CNTP timer (PPI 30) is per core and follows the foreground to core 1: `watch_enter` runs
  there.
- Core 1 keeps a heartbeat, `smp_cpu[1].heartbeat`, bumped at pause points and by `fg_main`'s
  idle loop.
- The SGI rescue (decision 6: core 0 sends SGI 1 when core 1 ignores Home for 2 s) is **not** in
  stage 2. It comes after `irq.c` lands.
- In stage 2 the watcher works exactly as on one core, just on core 1. Core 0 keeps the network
  and audio alive while it runs.

**Watchdog.**

- Core 0 feeds the hardware watchdog only while core 1's heartbeat has moved in the last 30 s.
  30 s is above every watcher limit, including the 30 s loading hint.
- So a core 1 wedged with IRQs masked still reboots the console, as today. A slow game, or one
  the watcher is already handling, does not.

**Suspend and the mini-dash.**

- The mini-dash's pause loop in `pump()` keeps only `sysui_overlay_frame`. Net, storage, Wi-Fi
  and audio already run on core 0 throughout. `audio_mute` becomes an `L_AUD` call.
- `suspend_persist` runs on core 1 and writes the snapshot under `L_FS`, one chunk at a time.
  Core 0's install slices interleave between chunks.
- The snapshot holds only program memory. No core 0 state is in it.
- Resume restores the program on core 1.
- Launching over a suspended game (🟦A's rule) does not change.

**Reboot and tryboot.**

- Any core that reboots (`pi_reboot`, `h_reboot`, the watchdog path, the fatal handler) first
  parks the other cores. It sends SGI 15 and gives them 10 ms to reach `wfe`.
- On a fatal fault on core 1, core 1 sends SGI 15 to core 0, then shows the fault screen.
- Stage 1's open check, whether a warm reboot takes the parked cores, is retested here.

## Order of work (each step measured on the Pi before the next)

1. **Primitives** (host-tested):
   - `spin.h`;
   - the three channels;
   - `chore_loop` skeleton;
   - `L_LOG`/`L_HEAP`/`L_MBOX` hooks in `kernel.c`, `dbg.c`, `stdlib.c`, `mb.c`/`mb.h` (🟧E reviews
     them first);
   - the shared-statics audit.
2. **The hand-over** with **no chores moved**. `USE_SMP=2`: core 0 idles and the foreground runs
   on core 1. Prove that frame times, watcher, suspend, Home and reboot are all unchanged.
   - **Built** (`smp_handover()` in `smp.c`, one call in `kernel_main` after `smp_init`). Core 0
     masks its IRQs, turns off its audio timer and its PPIs 26/27/30, saves the main thread's
     context and switches itself to its own 64 KB stack. It cleans its L1 by set/way, goes live
     (`spin_go_live`), and asks core 1 to take the context. Core 1 copies `HCR_EL2` and
     `CNTVOFF_EL2`, sets up its GIC CPU interface and PPIs 26/27/30, and resumes the main
     thread, which re-arms the 2 ms audio timer there. Core 0 enters `chore_loop()` (no steps
     yet; it drains `os_calls` and waits).
   - A boot self-test on cores 2 and 3 checks the A72's ordering: 2 × 50000 locked
     increments, and a seqlock core 2 writes while core 3 reads. Logged as `smp: self-test ...`
     and in `/v1/perf` `cores[0].selftest`.
   - **Fault stacks:** the vectors take `sp` from `exc_sp[core]` (🟧E, 6e79f1a). The hand-over
     gives core 1 the main thread's (`__stack_top`) and core 0 a fresh 8 KB one, so a fault on
     core 0 can't land on core 1's live stack. Core 0's 128 KB chore stack and the fault stacks
     come from the kernel heap: BSS has no 2 MB step to spare (the NOLOAD sections end at the
     pak, 256 MB).
   - **Pi check:** both kernels log the hand-over and a self-test `ok`, and `/v1/perf` shows
     core 0's chore passes. The front program's frame times, audio (`audio: steady`), a
     background tick, the watcher (a hang test), suspend/resume, Home and the mini-dash, a
     tryboot deploy and a warm reboot all behave as with `USE_SMP=0`.
3. **Audio** to core 0. It is the easiest move: the IRQ is already there.
4. **Net and the remote tools** to core 0, with `fg_call` for launch/deploy/pointer and the
   pending-HTTP reply.
5. **Storage and appmgr** to core 0. Then measure an install under a running game.
6. **Wi-Fi/BT** to core 0, always on. Test a game running while Wi-Fi is the only link.
7. **sysboot/RNG and the watchdog gate.** Then `USE_SMP=2` becomes the default.

**Measured at each step:**

- the game's frame times (`bg.front`) and the "abi: pump max" line, which should drop towards
  just `in`;
- core 0's busy % and its per-step maximums;
- `audio: steady`;
- the 4 MB `put` while a game runs;
- input-to-photon latency, which should be unchanged.

## Risks

- **Hidden single-core assumptions.**
  - Statics everywhere were written for one core: `cur`, the toast and log buffers,
    `ps_*`, `remote.c` state.
  - **Mitigation:** the audit in step 1; the hand-over step with no chores moved; and a debug
    `assert_core(n)` at the top of each core-owned module's entry points.
- **Lock waits move the stall instead of removing it.**
  - A game's file read can wait out core 0's storage slice (up to 1.5 ms).
  - A `net_send` can wait out one RX batch.
  - **Mitigation:** bounded holds, the hold-time log, then 2b's lock-free rings for net and
    audio.
- **Remote tools.**
  - `pinctl` deploy/launch needs the foreground. A hung or loading game makes those calls slow
    or return 503.
  - **Mitigation:** core 0 keeps answering status, logs, perf and reboot, so the console stays
    recoverable. That is better than today, where everything stops with the game.
- **xHCI shared between input and the system drive.** Both stay on core 1 until 2b. A
  `sysdrive` write burst still costs the game frames until then.
- **Heat and power.** Core 0 polls continuously. The WFE event stream bounds that.
  **Check:** idle temperature against stage 1.
- **Debugging.** Two cores make hangs harder to read.
  **Mitigation:** each core's last step goes into `/v1/perf` `cores`, and the fault screen
  reports which core faulted.
- **Ownership.** `abi.c`, `klog`, `usbhid`, `gic.c`, `mmu.c` and `sysboot.c` are 🟧E's;
  `sysui`/`wifi*` are 🟫G's; `watch.c` is 🟦A's. Stage 2 needs small, flagged hooks in each. The
  `pump()` split in `abi.c` is the big one: 🟧E reviews it.


## Step 4 implementation candidate (finish-smp)

At the time of this candidate, the default remained step 3 audio only. `USE_SMP=2` with
`EXTRA_CFLAGS="-DSMP_CHORES=7 -DSPIN_CHECK"` is an explicit hardware-test
candidate: audio, NIC/lwIP/nettime/remote server, and the Wi-Fi control FSM
run on core 0. This is not a claim that steps 5/6 are complete.

Hot network ABI calls and sockets inherit L_NET. Foreground HTTP client
polling and its existing callbacks stay on core 1 under L_NET: those callbacks
own installer/UI state and cannot be moved wholesale. Core 0 never waits for
a foreground reply while holding L_NET. Remote input, launch preparation,
OS replacement/confirmation and inbox installation use bounded fg_calls jobs.
HTTP requests wait up to 2 seconds and then receive 503. Cancelled/disconnected
jobs remain allocated until the consumer retires the queue reference; a reused
connection cannot receive their reply. OS request bodies are accepted only
after foreground preparation and a second migration check. Async OS commit
continues after disconnect, retaining its reboot/concurrent-upload guards.

Foreground input service preserves the unread-keyboard gate. Viewer input
uses the same foreground boundary; disconnect increments an epoch and requests
release so obsolete viewer commands cannot restore held buttons. Pairing
notices run on core 1. Lifecycle actions are claimed under a try-only NET lock
and execute after unlock; a remote launch waits for the launch-safe idle loop.
Foreground drains reject recursive busy-hook entry and do not run under
NET/FS/USB. Program names in status come from the last foreground snapshot,
so diagnostics stay reachable during a wedged game without reading freed
loader strings. The snapshot can be stale until the next foreground pause.

FatFs/sysdrive/storage and USB MSC queues inherit FS, and controller/input
entry points inherit USB, preserving NET -> FS -> USB -> AUD -> MBOX -> HEAP
-> LOG. The legacy filesystem busy painter is serviced before taking FS;
it cannot run on core 0 or under NET/FS/USB. USB callback hotkeys record an
atomic request and execute debug UI/reboot only on the foreground outside USB.
Core 0 disk activity feeds the hardware watchdog only while the foreground
heartbeat is recent; it never refreshes the application watcher heartbeat.

Host checks: `test/smp_host/run.sh`, `test/smp_host/run_network.sh`, existing
sysdrive/storage, remote upload, virtual input, pointer, Wi-Fi hook and viewer
fixtures. The network suite runs production cancellation and HTTP bridge code
with ASan/UBSan, plus real FatFs and inherited locks on two host threads.
These are not NIC/Wi-Fi throughput or interrupt-latency measurements.

Hardware gate before enabling NET/WIFI by default: continuous remote reachability
under a game and its 8-second loading hint, DHCP/rejoin, physical/virtual input,
concurrent uploads/downloads and shell HTTP callbacks, viewer/log streams,
OS async commit/disconnect, lock maxima/violations and audio underruns. Cold
file creation/USB recovery and foreground HTTP callbacks can still hold NET;
measure these paths before claiming bounded input latency. Public thread/jobs,
installer ownership, complete Wi-Fi UI os_calls and storage chore migration
remain later stages. Watcher dialog corruption is a separate open hardware
issue, not proven repaired by this change.


### Optional Bluetooth UART servicing

CH_BT is bit64, separate from CH_WIFI. An explicit candidate with audio,
network, Wi-Fi and Bluetooth uses `-DSMP_CHORES=71 -DUSE_BT=1 -DSPIN_CHECK`.
The core0 chore calls bt_kernel_frame continuously; the foreground frame
entry skips CH_BT. The complete BT host/UART/bring-up step inherits NET,
then its FatFs/key-store and gamepad/input callbacks use FS/USB respectively.
Do not wrap the whole step in USB: key persistence takes FS before input.
Existing bring-up/baud-change budgets are unchanged and need hardware lock
maxima measurements. This registration alone does not authorize activation:
the foreground touchpad ownership policy must first be published as a snapshot
(the old gamepad touch callback reads loader/game state under USB). Root owns
that companion change and Bluetooth performance/touchpad hardware validation.
This candidate did not change defaults; masks7/3 retain their existing meaning.
The current default and physical evidence are recorded at the top of this page.

## A quit game's snapshot removal (core 0)

`snapdel_chore` (`snapdel.c`) is one more step in core 0's loop, whatever
`SMP_CHORES` says. Quitting a game renames its suspend folder to a tombstone
and returns; the chore removes the tombstone's files one small step every
40 ms, each step under `L_FS` (a small file, an empty folder, or a chunk cut
off the end of the snapshot). `sd_owner` keeps the chore and the frame path
from stepping at once; the frame path (`snapdel_frame`, abi pump) steps only
until the chore loop has run (`sd_bg`). Idle, the chore looks at the card's
generation twice a second, so tombstones left by a power cut go after boot.
