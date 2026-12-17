# Safe stop: shut down and restart, save first

Status: built and host-tested; **not yet run on hardware** (see the test list
at the end). Phase 1 of the live-dash design.

There is one way the console stops. Shut down and Restart in the mini-dash,
the shell's `sys_reboot`, Ctrl+Alt+Del and the system-update reboots
(`sysboot.c`) all call `safestop_request_stop(how, flags)`. A game that is
running, or held in memory under the dashboard, reaches the card before the
reset.

## What happens

The request is only noted. It starts at the next pause point of the running
program (`prog_pause_point`), the one place a game can be frozen cleanly.

| What is open | What the stop does |
|---|---|
| A game in front | `SUSPENDING`, freeze, snapshot to the card (the loader's ordinary card suspend, with its progress panel), then the flush |
| A game held in memory (the dashboard is in front) | Written to the card (`suspend_persist`), then the flush |
| A game that can't be snapshotted (manifest `suspend: none`, or native threads) | Quit request with its 5 s save window, "Closing X" on screen, then the flush |
| A screensaver, modal app or microapp on top | It is closed first, as holding Home does; the stop starts at the program under it |
| Nothing | The flush |

The flush: `storage_write_flush` (game card), a tryboot promotion under way,
`sysdrive_flush` (system drive). Then Restart resets by watchdog as before,
and Shut down halts on the **Safe to unplug** card, where A or Enter starts
the console again.

## When a game cannot be saved

Nothing is lost silently. A stop someone asked for at the console waits on a
question with no timeout (a restart nobody asked for never asks: see
"Restarts nobody asked for" below):

| Case | Card | Choices |
|---|---|---|
| The card write failed | "X could not be saved" | **Go back** (first) / Shut down without saving |
| No room on the card | the same, "not enough room" | the same |
| It can't be snapshotted, and the player was not told yet (Ctrl+Alt+Del, the shell) | "X can't be suspended" | **Go back** / Close it and shut down |

The mini-dash's power screen already says when a game will be closed rather
than saved, so choosing there is the answer and it is not asked twice.

"Go back" cancels the stop. After a failed write the game is where the
freeze left it: suspended in memory, with the dashboard in front and Resume
on it. If the shell asked (`sys_reboot` cannot return), the shell starts again.

The game's own saves are flushed at `SUSPENDING` before any of this, so
"without saving" loses the resume point, not the saves.

Ctrl+Alt+Del a second time while a stop is under way resets at once, as it
always did. That is the way out if a stop is stuck.

## Restarts nobody asked for

A system update restarts the console on its own: after an OS package is
staged (`sysboot_tryboot`), after a developer install, and when a trial OS
was not confirmed and the console goes back to the old one. Nobody may be
there, so a question would hang for ever, and answering it for the player
would lose their game. These requests carry `SAFESTOP_F_UNATTENDED`:

- No game open, or a game that can be saved and whose write succeeds: the
  restart goes ahead exactly as before.
- The game can't be snapshotted, or its write fails, or the card is full:
  **nothing stops and the game is not closed.** The restart is put off.
  - A toast says so once: "Update waiting", with "Restarts when X is
    closed" (or "X could not be saved. Close it to restart").
  - The mini-dash's Status tab shows the same line as its first row until
    the restart happens.
  - It is tried again at the first pause point where no unsaved game is
    open: the game was quit, or it has reached the card since (a later
    suspend that worked). Then the restart goes ahead on its own.
- A restart or shut down the player asks for meanwhile works as usual (it
  asks, since they are there). "Go back" leaves the update waiting.

Starting the previous system from the recovery screen is chosen at the
console, so it is not unattended and asks like any other restart.

What waits is the restart, not the update: the OS is already staged and the
firmware's one-shot tryboot flag is already set, so whichever restart comes
next, the waiting one or the player's own, boots the new OS. Not checked:
after a power cut while it waits, the flag is gone and the next boot logs
"tryboot of os/next did not get healthy"; whether the staged OS is then
offered again depends on the updater and needs a look on hardware.

## The system drive at a stop: what is flushed, when, and by whom

Writes to the system drive are queued in RAM (`sysdrive.c`). They reach
the key in `sysdrive_flush`, and every stop ends in the same function,
`pi_stop_prepare` (`kernel.c`), which does three things in this order:

1. `sysboot_before_reboot`: a tryboot promotion under way is finished (it
   writes files, so the drive must still take writes);
2. `sysdrive_freeze`: FatFs loses the volume (`f_mount(0, "1:", 0)`). It
   waits for a call in progress on another core, and from then on every
   write is refused instead of queued. Nothing can slip in between the
   flush and the reset and be lost;
3. `sysdrive_flush(15000)`: everything queued goes to the key.

After the flush, `pi_reboot` arms a two-second guard for logging, records
the reboot marker, drains the serial log and calls `pi_watchdog_emergency`.
A restart from the network core works even if the foreground has stopped
sending heartbeats. Once the terminal reset starts, another core cannot
extend the countdown with its usual 15-second feed. The terminal loop also
reasserts the reset if a feed was already in progress. The halt screen
keeps its normal heartbeat until the user chooses **Start again**.

| Route | How it gets there |
|---|---|
| Shut down / Restart from the mini-dash | safe stop, `finish()`: game card flushed, then `pi_reboot` (restart) or `pi_stop_prepare` and the halt |
| An update's restart (`sysboot_tryboot`, the revert) | the same safe stop, unattended |
| Ctrl+Alt+Del | the same safe stop (`SAFESTOP_F_FORCE`) |
| Ctrl+Alt+Del again while it stops | `pi_reboot` at once |
| "Start again" after Safe to unplug | `pi_reboot` (the promotion is not run twice) |
| A stop asked for with nothing running, or from another core | `finish()` or `pi_reboot` |

**The unmount that was in `sysboot_tryboot`.** Before the safe stop,
`sysboot_tryboot` wrote the marker, set the one-shot flag, unmounted and
called `pi_reboot` on the next line. That unmount flushed nothing: FatFs's
unmount only forgets the volume, and the flush was, then as now, the one
in `pi_reboot`. What it did give was step 2 above, for that one route.
When the restart became a safe stop, the line was first left in place,
which was wrong: the stop can take seconds (a game is suspended and its
own saves go to this drive), ask a question, or be put off for hours, and
all that time every write to the system drive would have failed. So it
was taken out of `sysboot_tryboot`, and is now in `pi_stop_prepare`, where
it is the last thing before the flush on every route rather than on one.

`python3 test/stop_order_host/run.py` runs the real `pi_stop_prepare` and
`pi_reboot` against a model of the drive (a promotion's writes are
accepted and reach the key; a writer after the flush is refused; nothing
is queued at the reset; the halt followed by "Start again"; a second
request) and checks each route in the sources.

## Files

- `safestop.c` / `.h`: the rules, pure, every case a host test.
- `safestop_ui.c` / `.h`: the cards, pure drawing.
- `safestop_sys.c`: the kernel side.
- `sysui_power.c`: the mini-dash's Quit game question and power screen.
- `python3 test/safestop_host/run.py`, `python3 test/run_context_tab_ui.py`.

## Not done here

- **Checkpoint on the way to the dashboard.** Not built; see the section
  below for why and for what it needs.
- Reboots left as they were, because no game can be open: the recovery
  screen, the test-build auto-reboot, the legacy Quake glue.
- The "Safe to unplug" card is drawn over the last frame; the screen behind
  it is not blanked.
- `sys_reboot(PIN_REBOOT_POWEROFF)` now means the shut down above.

## Checkpoint on the way to the dashboard (not built)

The user's decision: going to the dashboard takes a checkpoint, with a
minimum interval. Today Y and the Dashboard row only freeze the game in
memory (`loader_home_hold`); a power cut then loses the session back to the
game's own saves. The save-first stop covers the orderly cases (it writes a
held game before any reset), not a pulled plug.

It is not built because the snapshot writer is blocking: `suspend_persist()`
compresses and writes in one call behind a progress panel, about 2 s for
Quake, and that would sit in front of the dashboard on every trip. The
writer belongs to the live-dash work (its design, section 2.6: compress into
memory at the pause point, write to the card in the background).

**The hook.** `loader_run_prog`, where a frozen game with `susp_ram` set
skips `suspend_persist`. That is the one place every "go to the dashboard"
passes with the game already stopped at a pause point.

**What the hook needs from the snapshot side** (also recorded in the
live-dash design, section 3.1 F):

1. Capture apart from write: compress the frozen program into memory at the
   pause point, in bounded time, with no card I/O and no progress panel; the
   card write runs later from the storage chore.
2. The snapshot already on the card stays valid until the new one is whole
   (write beside it, rename), so a failed checkpoint costs nothing.
3. A way to ask whether the card copy is current. Today `persisted` is one
   bit, and this stop path reads "held in memory and not persisted" as "must
   write". With checkpoints it has to tell none, queued, current and stale
   apart: a current copy means the stop has nothing to write; a queued one
   means it waits; a stale one means it writes again.
4. A result that can be waited on and can fail. The stop must not reset
   while a checkpoint is queued, and it must hear "card full" and "write
   failed" so it can ask (or, for an update's restart, put the restart
   off). `storage_write_flush()` should cover the queued snapshot.
5. A failed checkpoint leaves the game held in memory and reports; it never
   closes or evicts anything.
6. Quit game cancels a queued write for that game, or the deleted resume
   point comes back when the queue drains. The last-frame still likewise.
7. Per game, when the last checkpoint reached the card and how big it was,
   for the minimum interval (SD wear: 0.2 to 11 MB per trip).

**What this side then does.** At the hook: if the last checkpoint is older
than the interval, capture and queue; otherwise nothing. `safestop_sys.c`
changes in one place: "game held and not persisted" becomes the question in
item 3. The Status tab can show a failed checkpoint the way it shows a
waiting update.

## Power-off spike (not done: needs the console)

Real power-off is unproven on the Pi 400, so `pi_poweroff_attempt()`
(`kernel.c`) is separate and is only called when the kernel is built with
`-DSAFESTOP_TRY_POWEROFF=1`. It does what Linux does: writes the halt
partition (`0x555`) into `PM_RSTS` and resets, so the bootloader stops
instead of booting. Steps for the spike:

1. Read the bootloader config (`rpi-eeprom-config` under Linux): note
   `POWER_OFF_ON_HALT` and `WAKE_ON_GPIO`.
2. Build with `-DSAFESTOP_TRY_POWEROFF=1`, shut down from the mini-dash.
   Expected with `POWER_OFF_ON_HALT=0`: the SoC halts, HDMI drops, the power
   LED may stay on. Record current draw if a meter is to hand.
3. Press the Pi 400 power key (Fn+F10). Does it boot? Hold it 2 s, 10 s.
4. Set `POWER_OFF_ON_HALT=1`, `WAKE_ON_GPIO=0` and repeat 2 and 3. Expected:
   the 3V3 rail goes off and the power key brings it back.
5. If the reset never comes, the call returns after a second and the Safe to
   unplug card shows: note that it did.
6. Does Fn+F10 reach us as a key at all while running? Watch `/v1/input`
   for a report when it is pressed (it is expected to be handled by the
   keyboard controller, not sent over USB).
7. Decide the default from the results, then make `SAFESTOP_TRY_POWEROFF` a
   setting or the default.

## Hardware test list

0. **First, before anything else: a tryboot deploy still works and the
   card is clean after.** Deploy an OS the normal way (not `--direct`)
   with the dashboard open: it restarts into the new OS, the PC confirms
   it, and it is promoted (`sysboot` log: "tryboot: rebooting into
   os/next", then on the next boot the promotion lines, no "GAVE UP: key
   stalled", no "rebooting without promoting"). The serial log of the
   restart has `sys: flushed N sector(s)` when anything was queued. Then
   check the system partition on a PC (`chkdsk` / `fsck.vfat -n`): no
   errors, no lost clusters, `os/current` is the new version. Repeat with
   a snapshot-capable game open (it is saved first), and once pressing
   Ctrl+Alt+Del twice quickly right after a settings change: the
   partition is still clean.
1. Dashboard only: Home, Shut down, Shut down. Working card, then Safe to
   unplug. A starts again. Repeat with Restart.
2. Quake (snapshot game) running: Shut down. Suspend progress panel, then
   Safe to unplug. Start again: the dashboard shows Quake suspended; Resume
   lands where it was.
3. Hold Home (game held in memory), then shut down from the dashboard's own
   Settings: the game is written first. Boot, resume.
4. A native-threads game (vkQuake): the power screen says it will be closed;
   "Closing vkQuake", then the stop.
5. Ctrl+Alt+Del with Quake running: saved, then restart. Ctrl+Alt+Del with
   vkQuake: the question; Go back returns to the game.
6. Ctrl+Alt+Del twice quickly: immediate reset.
7. Card full: fill the card, shut down with Quake open: "not enough room";
   Go back leaves Quake resumable from the dashboard; "Shut down without
   saving" stops and the card says the resume point was not saved.
8. Pull the card during the suspend write: "could not be saved".
9. A microapp open over a game, then Ctrl+Alt+Del: the microapp closes, the
   game is saved, restart.
10. A system update with a game open (`pin deploy` tryboot): the game is
    saved before the reboot; the unconfirmed-revert reboot likewise.
10a. The same with vkQuake open (it can't be snapshotted): no question, the
    game keeps running, an "Update waiting" toast appears once, and the
    Status tab's first row says "Restarts when vkQuake is closed". Quit
    vkQuake: the console restarts into the new OS by itself. Repeat, but
    choose Restart from the mini-dash instead of quitting: it asks as usual
    and boots the new OS.
10b. The same with Quake open and the card full: "Quake could not be saved.
    Close it to restart"; Quake is still resumable from the dashboard.
11. Both themes, and each controller for the question's buttons.
