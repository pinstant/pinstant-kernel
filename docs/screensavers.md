# Screensavers and app categories

Status: v1, 2026-12-05 (🟥F). Kernel: `src/kernel/scrsave.[ch]`. Example
apps: SDK `apps/screensavers/` (clock, pipes, artshow). ABI proposal:
`docs/screensaver-rc7-abi.patch` (for 🟧E).

## 1. App categories

A program with manifest `"type": "app"` (not a game; ABI `PIN_APP_APP`)
must have a `"category"` from this fixed list. It is the same list the store
uses:

| Category | For |
|---|---|
| `Media` | players, viewers |
| `Internet` | browsers, chat, feeds |
| `Tools` | system and developer tools |
| `Utilities` | clocks, calculators, small helpers |
| `Streaming` | game and video streaming clients (MoonStream goes here) |
| `Screen savers` | screensavers (`"screensaver"` is accepted too) |

- `pin check` (pinpkg) enforces the list, ignoring case.
- Apps may request only `net`.
- Apps need no age rating.
- The dashboard groups the Apps tab by category and never lists screen
  savers as apps to launch. It shows them in Settings › Shaders instead.

## 2. Screensavers

A screensaver is `"type": "app"` with `"category": "Screen savers"`. Its
manifest `"suspend"` is `"none"`, whether or not it is written; pinpkg
rejects any other value.

### 2.1 Lifecycle (kernel)

- **Idle:** the kernel resets the idle clock on these inputs:
  - every key press or release;
  - a pad button press;
  - a stick or trigger moved past 8000 of 32767;
  - while the mini-dash is open, or while any program other than the shell
    runs.

  It never starts a screensaver during a game. A game may opt in later.
- **Launch:** the screensaver starts when the shell (dashboard) is in front
  and idle for the set time, provided that:
  - the mini-dash is closed;
  - no card job is running;
  - the shell has not called `screensaver_inhibit`;
  - ethernet carried no more than 400 frames in the last 10 s (a download
    or remote install would otherwise freeze).

  It runs at the shell's next pause point (present, vsync or yield),
  **nested inside it**:
  - The shell is frozen, not unloaded. Its context, memory, GPU buffers
    and display planes stay as they are.
  - The screensaver gets its own memory slot, `SLOT_SAVER`
    (`0xEC00_0000`, 256 MB, the top of the old shell slot).
  - It gets its own context and its own BOs from the shared pool.
- **argv[1]:** `"tz=<IANA zone> store=<default store URL> [preview=1]"`.
  `boot.launch_reason` = `PIN_LAUNCH_SCREENSAVER` (6, proposed).
- **Granted:**
  - `net`, if the manifest asks for it (read-only use, e.g. the store's
    public catalog);
  - Wi-Fi service while it runs.
- **Not granted:**
  - sound: the shell's audio stays muted, its queue kept;
  - the mini-dash: Home or guide wakes instead;
  - suspend or quit requests;
  - any other permission.
- **Wake: the fast path.** The first unhandled key press, pad button or stick
  movement wakes it. The kernel does all of this itself, without waiting
  for the screensaver:
  1. Inside the screensaver's input poll, the kernel puts the shell's last
     committed frame back on the HVS. That frame is complete, because the
     shell was frozen right after committing it. It shows at the next
     vblank, so the dashboard is visible within one frame.
  2. It marks the screensaver killed.
  3. The same pause point switches away. The screensaver never runs
     another instruction and gets no event.
  4. The kernel tears it down: BOs, files, sockets.
  5. It copies the current key state to the shell, so the waking key is
     never delivered as a KEY_DOWN. Its release still arrives as a stray
     KEY_UP, which shells already ignore.
  6. It unmutes audio, pushes `PIN_EV_RESUMED` to the shell
     (value = µs away) and returns from the shell's pause point. The
     dashboard simply carries on.
- **Logs:**
  - `scrsave: starting <id> after N s idle`
  - `scrsave: woke: dashboard shown X us after the input, <id> torn down and
    the dashboard running after Y us`

  X covers the input poll to the HVS flip. Y also includes the teardown.
  USB polling adds up to one frame before X starts, because the screensaver
  polls at each present.
- A screensaver that exits by itself or crashes also returns to the shell.
  The kernel then waits a minute before trying again.

#### Background tick (🟪D)

A frozen dashboard can't keep the network moving: the web store's
long-poll and reports, phone uploads and downloads all run in
`pin_shell_poll()`. An idle screensaver (not a Preview) therefore gives the
shell a slice about once a second:

1. Every `SCRSAVE_TICK_MS` (1000), the screensaver's pause point parks it
   (`prog_park`, `PROG_PARKED`), and `loader_run_prog` returns `LOADER_PARKED`
   up to the shell's pause point.
2. That pause point returns to the shell with `PIN_EV_BG_TICK` (42, proposed).
   During the slice:
   - the shell's display commits are kept but not shown;
   - its input isn't read, so keys stay queued for the screensaver, which
     wakes on them as before;
   - Home and Guide aren't handled.
3. The slice ends at the shell's next `display_commit` or `wait_vsync`, or at
   any pause point after `SCRSAVE_SLICE_MAX_MS` (100). The screensaver then
   runs on (`loader_guest_continue`).
4. The screensaver is ended first, as a wake, when the shell in its slice
   calls `app_launch`, `app_resume`, `app_resume_id`, `app_quit_suspended`
   or `screensaver_inhibit(1)`.
5. If the shell itself ends during a slice, the screensaver is torn down
   without touching the display.

The dashboard handles a slice with `pin_shell_poll()` and `wait_vsync`, and
draws nothing. It ends the screensaver (`screensaver_inhibit(1)` then `(0)`)
when a web store command is waiting or a store job runs. Everything stays on
the foreground thread, so it fits the SMP stage 2 plan unchanged. The log
counts the slices at the end of each run: `scrsave: N background slices for
the dashboard, longest X us`. Host test: `test/scrsave_host/run.sh`
(`test_bgtick.c`, a fake loader on ucontext).

### 2.2 Settings: `sys:/system/config/screensaver.json`

```json
{
  "timeout_min": 5,
  "rotation": ["org.pinstant.saver.clock", "org.pinstant.shader.equaliser-city"],
  "audio_rotation": ["org.pinstant.shader.equaliser-city"]
}
```

The regular rotation runs on idle without music. Idle while playing and the
mini-dash visualiser use the audio rotation. Each list holds up to 64 unique
package IDs in selection order. Only installed, playable members are eligible.
Audio membership requires `music_visualiser: true` or the `visualiser` tag.

The OS advances to the next member on each start. Empty lists stay empty.
On upgrade, a previous specific choice becomes the first entry. With no
specific selection the initial lists use ordinary savers and reactive shaders
respectively. The dashboard writes explicit lists on the next edit.

- **Writing:** the dashboard writes this file into its save root, which is
  `1:/system/config` for a system-drive shell (`PIN_ROOT_SYSTEM`
  `config/screensaver.json` works too). Write it atomically, as `pin_save`
  does.
- **Reading:** the kernel reads the file once per idle stretch, after 50 s
  idle, so changes apply from the next idle period. It never polls.

### 2.3 Settings and playback

Settings → Shaders shows every installed saver. Select one and choose
**Add to screen saver rotation** or **Remove from screen saver rotation**.
Audio-reactive shaders also offer **Add to audio rotation** or **Remove from
audio rotation**. Preview leaves both lists intact.
Uninstall removes both memberships only after the job succeeds.

While music plays, the OS shows the title, artist, album art and input hints
at the bottom left. Left and Right or LB and RB change tracks. Up advances
the shader and Down goes back. Transport, media and volume keys keep the
saver visible. Other wake inputs return control to the owner.

### 2.4 ABI (proposal, `docs/screensaver-rc7-abi.patch`, applies to SDK a3ad698)

- `PIN_LAUNCH_SCREENSAVER 6`.
- `int screensaver_run(const char *id)`: shell with `apps.manage`. Maps to
  `scrsave_run(cur, id, 1)`.
- `int screensaver_inhibit(uint32_t on)`: shell. Maps to
  `scrsave_inhibit(cur, on)`.
- Table 96 → 98 entries.
- No manifest flag is needed: the category says it.

### 2.5 Writing one

See SDK `apps/screensavers/README.md`. The short version:

- Draw every frame; the kernel does the rest.
- Keep no state you can't lose: no event comes before the end.
- Use `ss_args_parse` for the arguments.
- The SDK libm has no `asinf`.

## Data-only screensavers run by an engine

A screensaver package may carry no program: `"type": "app"`, `"category": "Screen savers"`,
`"requires": {"format": "<format>"}` and `"content": [...]`, exactly like an engine-run game
(PLATFORM_PLAN.md 6d). It counts as installed and usable (`playable`) while an engine that provides
the format is installed, and is listed in Settings > Shaders like any other. When it is its
turn, `scrsave_run` asks `games_saver_engine()` to arm the engine request and starts the **engine's**
ELF in the screensaver slot; the game folder and the save folder are the screensaver package's own
(so a cache the engine writes there goes when the package is uninstalled), the engine folder is the
engine's. Launch arguments, the wake path and the background tick are unchanged. An engine that a
screensaver needs is not uninstalled under it (`games_engine_users`). The first user is the shader
engine (format `shadertoy`): SDK docs/shader-savers.md. Host test: test/storage_host.
