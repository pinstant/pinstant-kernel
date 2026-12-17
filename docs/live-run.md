# Live run: a game keeps running under the dashboard

Agent D, 2026-12-11. Code: `src/kernel/liverun.c`, `liverun.h`; hooks in
`loader.c`, `abi.c`, `bgsched.c`, `suspend.c`; host test `test/liverun_host`.
The shell's side is PLV1 (`pin_live_view.h`, [live-view.md](live-view.md));
the game's side is in the SDK's `docs/live-view.md`.

## What happens

Hold Home in a game. If `liverun_can()` says yes, the game is not frozen at
its pause point: `liverun_enter()` marks it live and switches back to the
loader exactly as a freeze in memory does. The game stays in the game slot
as `PROG_SUSPENDED` with `susp_ram = 1`, so everything that already handles
"a game held in memory" (the suspended list, resume, quit, safe stop, the
launch of another game) sees what it always saw. `liverun_is(p)` is the one
extra fact. `struct prog` is unchanged (it is written into snapshots); all
live-run state is one static struct in `liverun.c`.

OS 7: all of this follows the user's setting "Keep games running in the
background" (dashboard Settings > System, off by default). The shell says it
with its stay call (`loader_shell_stay`, which calls `liverun_allow`); off,
`liverun_can()` is false and the shell is not kept loaded, which is OS 6.
The choice is kept while the shell is restarted or evicted and is off at boot.

`liverun_can()` is false, and the game is frozen in memory as before, for a
game that owns threads (PTH1), without the HVS view planes, without the
slice timer, or when it is already being quit or killed.

## Where the game runs: time-sliced on core 1

The game shares core 1 with the front program (the dashboard). There is no
second scheduler and no new lock:

- When the front program's display list is queued, it has nothing to do
  until the vblank. `show_set()` calls `liverun_front_wait()`, which gives
  the game slices until the flip has latched. A slice is at most the time to
  the next vblank less 1.5 ms (`liverun_budget`).
- A slice ends when the game reaches a wait: the commit gate, a vsync wait,
  a GPU fence, a sleep (`liverun_yield` from those ABI calls), or when the
  slice timer fires. The timer is CNTHP (PPI 26), the interrupt bgsched
  already owns; `bg_irq_c` passes it to `liverun_timer_irq()` when no
  background tick is running.
- The timer preempts only when the interrupted code is the game's own
  (ELR inside its slot). In kernel code it re-arms for 50 µs and tries
  again. So the kernel is never preempted, and the ABI's "main context
  only" rule holds without locks.
- The GPU job queue and the audio mixer already run from core 0 and serve
  both programs.

`liverun_settle()` and `liverun_quit()` drive the game without a front flip
(`drive()`), in 8 ms steps, when the kernel needs it to reach its pause
point or to end.

## Display

At entry the game's last planes are remembered. PLV1 `place()` puts them in
the HVS view set under the shell's plane; each commit of the live game
replaces them (`liverun_present`). The game does not flip the display
itself. A gate (`struct liverun_gate`) lets it continue only once a front
display list built after its commit has latched, so a buffer is never
rendered into while it is scanned out; the gate opens by itself after
100 ms if the front program stops flipping.

## What the game is told

| When | Event |
|---|---|
| entry | `PIN_EV_BACKGROUNDED`, value `PIN_BG_NO_INPUT \| PIN_BG_THROTTLED`; input is set neutral |
| the shell places with `PIN_LIVE_PLACE_REST`, or the rectangle grows by more than a quarter | `PIN_EV_VIEW_CHANGED`, value = w, value2 = h (`liverun_suggest`: at least the rectangle, the screen's shape, width a multiple of 32, at least 320 wide; nothing for less than a quarter smaller) |
| back in front, and before a freeze for a snapshot | `PIN_EV_FOREGROUNDED` |

A game that still commits a plane of more than twice the suggested area
1.5 s after `VIEW_CHANGED` is paced at half rate (`liverun_div`).

## GPU

The V3D runs one job at a time, first in first out, and a started job is
not stopped. `liverun_gpu_gate()` holds the first render job of each game
frame until either the front program has just begun its flip wait (within
1 ms) or the time left before the vblank covers what the game's frames have
been taking (a running estimate, `liverun_gpu_est`; a frame not finished in
the wait it started in counts as a whole frame). The game's later jobs in
the same frame follow freely.

## Sound

Entry: `ax_owner_filter_paused(p, 0)`; first slice: muffled. Before a
snapshot or another game (`liverun_settle`): closed, with 300 ms of running
so the sweep is heard, then the freeze. Back in front: open. Owners the
audio layer exempts (media) are not touched.

## Switching

`suspend_persist()` calls `liverun_settle()` first, so `loader_make_room()`,
`loader_suspend_to_card()` and safe stop all get a frozen game that was told
it is in front. `loader_quit_suspended()` goes to `liverun_quit()`,
`loader_kill_suspended()` to `liverun_drop()`.

## What a misbehaving live game can do (honestly)

Everything runs at EL2 in one address space. A live game is no more
isolated than a game in front.

- **A fault** (bad pointer, undefined instruction) goes to `exc_handler`:
  the whole console panics and resets, as with a game in front today.
- **Spinning in its own code:** preempted every slice; the dashboard keeps
  its frame rate. There is no hang detection for a live game yet (the app
  watcher looks at the front program).
- **A long kernel call** (a large file read): the slice timer cannot cut
  in, so the dashboard's next frame is late by as much. Measured once with
  Quake loading a map: one slice of 70 ms.
- **Scribbling on memory** it does not own: possible, as for any program.

## Limits known today

- The game stalls while the shell is loaded after the held Home (about
  0.25 s), while the mini-dash is open over the dashboard, under the
  screensaver or a modal app.
- The remote reboot (`pinctl reboot`, `deploy-os`) does not write a held
  game to the card first; the mini-dash's Restart does. This was so before
  live run.
- Front-program "busy" figures in `pinctl perf` include the time the live
  game runs inside the flip wait, so they read high while a game is live.

## Numbers and tools

`pinctl perf --json` has a `live` block (fps, CPU share, slices, preempts,
deferrals, render and suggested size, divider, GPU estimate and holds).
`pinctl burst arm --front`, then `burst get DIR`, records the composed
planes at successive flips of the front program
(`/v1/debug/burst`, `remote.c`): the only way to look at a morph.

## The resident shell

A shell that calls `app_launch(NULL, "", PIN_LAUNCH_F_STAY)` is no longer
unloaded when it launches or resumes a game. Its launch call parks it
(`loader_shell_park`: the same `prog_park` a screensaver uses to step
aside); `loader_shell_session` runs the game, then continues the shell
instead of starting it, with the boot block (`launch_reason`,
`last_exit_code`, `last_app_id`) rewritten as a fresh start would have had
it. The call returns 1.

- Parked, it runs nothing: no ticks, no events, no timers of its own. Its
  planes leave the screen (the last picture stays until the game shows its
  own) and its pointer goes; its next commit takes the display back.
- It keeps its memory and GPU buffers. `loader_shell_evict()` unloads a
  parked shell; the session then starts it afresh, exactly the old path.
  It is called when a game's GPU buffer allocation fails on the
  foreground core (one retry follows). A worker's failed allocation does
  not evict. Host test `test_evict_site.py`; not exercised on the Pi yet.
- A shell that crashed, hung, was replaced by an update or did not ask is
  started afresh as always. A newly started shell asks again.
- With `USE_FG_CORE3` the parked shell's context simply waits; the
  foreground thread hops to core 1 for the game and back.

Host test: `test/appthreads_host/test_resident_shell.py` runs the real
session loop with a scripted shell and games through real context
switches. Not yet run on the Pi.
