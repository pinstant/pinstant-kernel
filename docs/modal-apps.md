# Modal apps and microapps

Status: kernel, SDK UI kit and two examples are done and host-tested (agent 🟥F, 2026-12-05).
Still needed: the ABI entries (🟧E), the mini-dash list (🟫G), Settings › Theme writing
`theme.json` (🟪D), and measurements on the Pi.

## What the user asked for

> there should be a special app type that apps can be that doesnt kill the dashboard; it pauses it
> and opens a "modal" using the dashes theme etc. this would be perfect for apps like a calculator
> etc. quitting it should go back to the dash INSTANTLY, and launching shouldnt be far off. a
> smaller subset of that are microapps - they are available in the minidash. they do smaller
> things, but are available even when a game is running. I suspect our social chat will be
> implemented as a microapp

## The manifest

An app (`"type": "app"`) chooses how it is shown with `"presentation"`:

| `presentation` | Shown | Started from | Slot |
|---|---|---|---|
| `"full"` (default) | full screen; the dashboard is unloaded, as for games | dashboard | game slot (1 GB) |
| `"modal"` | as a window over the frozen, dimmed dashboard | dashboard (`app_launch`) | guest slot (224 MB) |
| `"micro"` | as a window over the mini-dash; over the dashboard when started from there | mini-dash, or dashboard | micro slot (32 MB) from the mini-dash, guest slot from the dashboard |

pinpkg accepts `presentation` only for apps. A screensaver can't set it, and modal apps and
microapps are never suspended. Modal apps and microapps get the same permissions as other apps:
`net` if they ask for it, and nothing else.

## How it runs (kernel, `src/kernel/guest.c`)

These apps use the same nesting trick as the screensaver (`docs/screensavers.md`). The program
underneath is frozen, never unloaded.

- **Modal app.** The dashboard calls `app_launch(id)`. For a modal or micro app, the kernel runs
  the app inside that call, in the guest slot (`SLOT_SAVER`, `0xEC00_0000`, 224 MB), on its own
  context. `app_launch` returns 0 when the app has ended, and the dashboard then gets
  `PIN_EV_RESUMED`. The dashboard's last frame stays on the main HVS plane the whole time.
- **Microapp.** The mini-dash calls `guest_micro_open(id, hid)` from its own loop, which already
  runs inside the paused game's (or dashboard's) pause point. The microapp runs in the micro slot
  (`SLOT_MICRO`, `0xFA00_0000`, 32 MB). Under it the game stays paused exactly as it is while the
  mini-dash is open: no frames, audio muted. A microapp therefore costs a running game nothing.
  - While the microapp runs, `loader_overlay_active()` is false, so it gets the keyboard and pads.
  - Pressing Home closes the microapp, not the mini-dash.
  - When it ends, the mini-dash carries on with its panel still shown.
- **The window.** The app commits one plane as usual (`display_commit`). For a guest app the
  kernel does not scale that plane to full screen. It shows it on a new HVS **guest layer**:
  - at its source size, centred (or at `dst_x`/`dst_y` if `dst_w`/`dst_h` are set), clamped
    on screen;
  - ARGB8888 is per-pixel alpha, not premultiplied; that is how the rounded corners are drawn;
  - a modal app's window sits under the debug log and the mini-dash, above a full-screen black
    scrim whose strength comes from the theme (60 % dark, 40 % light);
  - a microapp's window sits above the mini-dash, with no scrim;
  - `hvs_set_guest()` in `hvs.c` handles this. The scrim is a 16x16 black buffer scaled by the
    HVS, so it costs no memory bandwidth.
- **Quit is instant.**
  - When the app calls `sys_exit`, `loader_run_prog` calls `guest_hide()` **before** the
    teardown. The window goes at the next vblank (one display-list rewrite, the same flip the
    screensaver wake uses). Then the BOs, files and sockets are freed and the caller's pause
    point returns.
  - **Home** works the same way: the window goes at once, then the app gets `PIN_EV_QUIT_REQUEST`
    with a 500 ms grace to save. If it takes longer, it is killed. The user never waits on the
    save, because the dashboard frame is already on screen.
  - B or Esc is the app's own business. The examples exit on it.
- **Launch is fast.** Nothing is unloaded and the shell is not restarted. Launch costs one small
  ELF read from the card plus the app's first frame. The examples are ~670 KB, most of which is
  the font atlas.
- **Keys.** Neither kind of app sees the key that opened it as a press. The modal app inherits
  the dashboard's held keys. The mini-dash passes its current keyboard report as `hid`. Held keys
  go back to the dashboard on return, as after a screensaver.
- **Not in v1:**
  - no screensaver over a modal app; the idle timer only runs on the dashboard itself;
  - no sound for microapps, because the mini-dash keeps audio muted;
  - windows are not scaled;
  - only one guest of each kind at a time.

### Why microapps only run while the game is paused

The brief offered two options:

1. Run a microapp only while the mini-dash is open and the game is paused.
2. Give it a strict per-frame budget next to a running game.

I chose option 1, for these reasons:

- The Pi 400 has four cores, but the kernel is single-core and cooperative. A per-frame budget
  would take time out of the game's frame.
- It would also share the caches and the GPU pool and disturb frame pacing, exactly where game
  speed matters most.
- The mini-dash already pauses the game cooperatively, so option 1 needs no new scheduling.
- The network keeps running in the paused loop (`netabi_pump`, Wi-Fi), so a chat microapp can
  talk while it is open.

The cost is that a microapp does nothing while it is closed. Two cheap hooks cover what closed
apps need:

- `micro_badge(count, text)`: set or clear this app's badge on its mini-dash tile. The badge
  outlives the app until it is cleared or the console reboots.
- `micro_notify_at(when_us, text)`: "raise my badge at this time". The kernel stores
  `{id, time, text}`, one per app. It checks the earliest time with one compare at each pause
  point (about 1 ns for a game) and raises the badge. If sysui provides `sysui_notify()` (weak
  hook), it also calls that. No app code runs. The Timer uses it for "countdown finished".

**Update (user decision):** the UI still only runs with the mini-dash open and the game paused,
but a microapp may now also have a **background tick** run by the kernel on a strict budget, see
[Background ticks](#background-ticks), and post **toasts**, see [Toasts](#toasts).

**Chat later.** Messages arriving while the chat is closed need a server push, not app code. The
plan is one kernel-side long-poll to the store's social endpoint, run only on the dashboard, in
the mini-dash, or between game frames under a byte and time budget. It would fan out to
`micro_badge` for the app that owns the conversation. That needs a store API from 🟨C and is not
built. A stub Chat microapp would only show "coming soon", so I left it out.

## Theme

`theme_get(struct pin_theme *)` (any program) returns:

- mode (dark or light);
- 16 colour tokens: background, surface, raised, line, text, dimmed text, accent and its
  highlight and pressed shades, text on accent, the four status colours, scrim, and the
  focus-ring gap;
- corner radius, focus-ring width, text scale, a reduce-motion flag, and the font family.

The kernel derives the palette from `sys:/system/config/theme.json` (path is
`SYS_DRV "/system/config/theme.json"`). It reads the file at each guest launch, so changes in
Settings show up the next time.

**Proposed shape for 🟪D's Settings › Theme** (only these keys are read; anything else, such as the
background image, is ignored):

```json
{
  "mode": "dark",
  "accent": "#a32258",
  "text_scale": 100,
  "reduce_motion": false,
  "background": { "kind": "image", "path": "..." }
}
```

- `mode` is `"dark"` or `"light"`.
- `accent` is `#rrggbb`. Raspberry `#a32258` is the default.
- `text_scale` runs from 75 to 200. pinui does not apply it yet.

The palette rules:

- **Dark:** the `src/ui/ui_tokens.h` neutrals (Carbon, Graphite, Slate, Mist). The accent
  highlight is the accent mixed 28 % towards white, the pressed shade 35 % towards black.
- **Light:** a neutral light set. A pale accent is darkened so it stays readable on white.
- **Both:** text on the accent is dark or white depending on the accent's luma.

The rules live in two places: `guest_theme_derive` (kernel) and `pui_theme_default` (SDK).

**Glass (7.2).** The dashboard's Settings › Theme also writes `"glass"` (`"off"`, `"simple"`,
`"blur"`), `"glass_blur"` and `"glass_dim"`, and the kernel reads them the same way the dashboard
does (`src/ui/ui.c` `theme_load`):

- `glass_blur` is on the blur's own scale, 0 to 30. 30 is the slider's 100 % (the old scale's
  30 %; above that the blur barely changed). An older file's 0..100-in-tens value is mapped as
  the dashboard's `blur_migrate` maps it. `struct pin_theme` gives it in `glass_blur`; 0, or the
  `GLASS` flag clear, means no blur.
- `glass_dim` runs from 50 to 100 in fives, dark theme only; 75 is the look from before the
  setting. The darkening (256 minus the share of the frame that shows) scales with dim / 75.
  `struct pin_theme` gives it in the field that was `_reserved[1]` (0 from an older kernel = 75).
- The mini-dash's glass follows both.

## Window glass (7.2)

the project owner, 2026-12-13: "the microapps that open a modal app should have glass backgrounds too". A
modal app's or microapp's window gets the same glass as the mini-dash's panels: a blurred,
dimmed copy of what is behind it, with the window's rounded corners. The OS draws it; apps
only leave their background clear.

How it works (`guest.c` `glass_build`, `sysui_glass.c` `sg_build_window`, `hvs.c`):

1. At the window's first frame (and when it moves or changes size), if the window is ARGB, the
   theme's glass is on, and the app has not opted out, the kernel reads the planes below the
   window from `hvs_planes`. It takes the game or dashboard frame, its view, the mini-dash and
   a pinned guide. It leaves out the window, its scrim, toasts, the transfer card and the
   pointer.
2. It samples the window's rectangle (plus 4 small pixels either side) at 1/8 size, blurs it by
   Glass blur, tints it with the theme's background, and darkens it by Glass dim, exactly as
   the mini-dash does.
3. It scales the result up to the window's size, sampling at exact screen positions. It cuts
   the result to a rounded rectangle with pinui's `pui_window_frame` radius (theme radius x
   3/2), anti-aliased the way pinui does it.
4. The result goes into one fixed 8 MB buffer (`0x2D20_0000`, memory map below), big enough for
   a 1920x1080 window. The HVS shows it as a plane between the scrim and the window, with
   per-pixel alpha (`hvs_set_guest_backdrop`, +17 dlist words, worst case 394 of 400).

It is a frozen frame. Under a modal window the screen holds still anyway: a paused game, or the
dashboard under a dialog. The log line `guest: window glass WxH at X,Y from N planes, blur B dim
D, T us` gives the cost.

- **In a mini-dash tab** there is no separate glass: the window sits on the panel, which has its
  own. The panel draws nothing in the body while the app runs there, so a clear background shows
  the panel's glass.
- **Apps:** `theme_get` sets flag 4 (`GUEST_THEME_WINDOW_GLASS`; pinui `PUI_THEME_WINDOW_GLASS`)
  for a modal app or microapp that gets glass. pinui's `pui_window_frame` then leaves the
  background clear and draws only the rim. `pui_window_bg()` gives apps that paint their own
  background the right fill. Cards and buttons stay opaque. No new ABI slot: the call is
  `theme_get`, with a flag bit and the field that was reserved.
- **Opt out:** `"window_glass": false` in pin.json (pinpkg checks it; modal and micro only).
  Theme glass off gives no glass, and the apps draw their opaque background as before.
- **XRGB windows** get no glass: it would be hidden.

## SDK UI kit: pinui (`include/pinstant/pinui.h`, `runtime/libpinui`, MIT)

Link it with `"libs": ["pinui"]`.

- **Drawing:** software ARGB canvas. Anti-aliased rounded rectangles and rings, plus text in four
  baked Plus Jakarta Sans faces: caption 20, body 26, title 36, display 72 (digits and a few
  symbols). The atlas is 364 KB; the font is OFL.
- **Input:** `pui_input_event()` turns `pin_event`s into navigation bits and typed text:
  - d-pad, arrows and the left stick move;
  - A or Enter = OK;
  - B or Esc = Back;
  - X or Backspace = Erase;
  - Y = Alt, Start = Menu, LB/RB or Tab = previous/next;
  - QUIT_REQUEST and card removal set `quit`.

  Typed text lives for one frame only and is never logged.
- **Controls:** immediate mode. Window frame with title, button, list and one-line text field.
  Focus is spatial: the nearest control in the pressed direction. The focus ring uses the theme's
  accent highlight with the gap colour inside it, as on the dashboard.
- **Window:** `pui_window_open(w, h)` sets up a canvas in cached RAM and two scanout BOs.
  - `pui_window_present()` copies the canvas to the hidden BO and commits it as ARGB.
  - `pui_window_idle()` re-latches the current buffer. Use it when nothing changed; it is still
    a pause point.
- **Theme:** `pui_theme_system()` calls `theme_get` when the kernel has it. Otherwise it fills in
  the dark Raspberry default.

**PC harness:** `apps/modal/host/`. It provides a fake kernel table:

- events come from a script;
- the window is composited over a fake dimmed dashboard (or a fake mini-dash for `micro`);
- each `shot:<name>` writes a PPM;
- `HOST_THEME=light` and `HOST_ACCENT=rrggbb` try other themes.

```
sh apps/modal/host/build_host.sh apps/modal/calculator calc.exe
./calc.exe out "t:12+7 k:28 idle:1 shot:a pad:down pad:a shot:b"
```

## Examples (SDK)

- **Calculator** (`apps/modal/calculator`, `org.pinstant.app.calculator`, Tools, modal):
  - a four-function calculator with chained operations, percent, sign change and backspace;
  - keyboard sums (Enter is equals), or the pad: A presses, X deletes, Y clears;
  - keeps the last result on quit;
  - host test: `test/test_calc.c`, 30 cases.
- **Timer** (`apps/micro/timer`, `org.pinstant.micro.timer`, Utilities, micro):
  - stopwatch and countdown, stored as start times, so they keep running while the Timer is
    closed (reset after a reboot);
  - a running countdown calls `micro_notify_at` (compiled in once the rc8 header is in the SDK);
  - host test: `test/test_tmr.c`.

Both are packaged in their `dist/` folders.

## Background ticks

The user's words: "they shouldnt run while a game is running, but they can have a micro kernal -
runs once every 10 frames, gets 2ms max, plus any time "spare" - ie if there is time after
rendering frames. OS should control it."

Code: `src/kernel/bgsched.c` / `bgsched.h`; host test `test/bgsched_host` (`CC=clang bash
test/bgsched_host/run.sh`).

### The app's side

- The manifest says `"background": true` (microapps only; `pinpkg` checks it).
- The console starts a **separate background instance** of the app: the same ELF, in its own
  resident memory (32 MB unless the manifest's `"background_memory_mb"` says otherwise, up to 64;
  see "Memory map"), launched with `PIN_LAUNCH_BACKGROUND` (9). It shares only the save folder
  with the UI instance. The UI instance is unchanged: it runs only over the mini-dash.
- The background instance does its setup and calls `micro_background(tick)`, which never
  returns. SDK: `pin_micro_is_background()` and `pin_micro_background(tick)` in
  `include/pinstant/pin_micro.h`.
- From then on only the kernel calls `int tick(uint32_t budget_us)`. Returning nonzero asks for
  more time (spare slices); zero means "nothing to do until my next tick".
- What a tick may use: the network (TCP, UDP, DNS), time, memory, the log, `micro_badge`,
  `micro_notify_at` and `toast`. Everything else returns `PIN_E_ACCES`: no drawing, input,
  audio or files. `event_poll` returns 0. `sys_yield` and `time_sleep_us` end the slice; the
  tick carries on from there in the next one.
- Setup (before `micro_background`) runs in the same slices and gets 2 s of CPU in total, else
  the app is parked.

### When it runs

- At most **once every 10 frames** of the program in front (game or dashboard), with a **hard
  2 ms budget**. Never while a modal app, a microapp's UI, a screensaver or the mini-dash is up.
- The hook is at the start of `show_planes` (the front program's `display_commit` /
  `wait_vsync`): the game has finished its frame and is about to flip. The kernel knows when
  the last flip latched (`hvs_last_latch_us`), so the **headroom** is the time to the next
  vblank.
- **Base tick:** runs when 50 % of (headroom - 1.5 ms) is at least 2 ms, i.e. the game used
  less than about 11 ms of its 16.7 ms. If it is due but there is no room, it waits. After 10
  more frames it may use the raw headroom if 2 ms + 0.3 ms still fits before the vblank. If it
  doesn't (a game at ~15 ms a frame), it **starves**: the game's frame always comes first. That
  is the `force_late_ok = 0` default; see the question below.
- **Spare slices:** only for an app whose last tick asked for more, only when 50 % of
  (headroom - 1.5 ms) is at least 0.5 ms; capped at 4 ms. A game near its budget gives none.
- One slice per present, round-robin over the background apps (2 slots).

### How the budget is enforced (not cooperative)

- The tick runs with IRQs unmasked and the EL2 physical timer (CNTHP, PPI 26 through the
  GIC-400) armed for the slice. Outside slices IRQs stay masked as before. `HCR_EL2.IMO` routes
  IRQs to EL2; vector slot 5 (IRQ, SPx) in `boot.S` goes to `bg_irq_entry`.
- The interrupt saves the full register file (x0-x30, q0-q31, FPCR/FPSR, ELR/SPSR; 800 bytes)
  on the tick's stack. If the interrupted PC is **in the app's slot**, the kernel switches
  straight back to the scheduler: the slice is over, and the next slice resumes the tick exactly
  where it stopped. Nothing is aborted, so the app's heap is never left half-written.
- If the PC is **in kernel code** (an ABI call such as `net_send`), the kernel is not
  re-entrant, so the timer is re-armed for 50 us and the app is stopped as soon as it is back in
  its own code. That time is counted against it.
- At boot `bgsched_init` checks that a 100 us timer really interrupts; if not, background ticks
  stay off and the log says so.
- **Parking:** a base tick that the timer has to stop is an overrun (a spare slice running out
  is normal). Five overruns in a row park the app until reboot, with a log line:
  `bgsched: <id> parked: over its 2000 us budget 5 times in a row (longest N us)`.

### Accounting

`pinctl perf` prints a line per background app from `/v1/perf`'s `bg` block: state
(init/ready/parked), CPU ms, ticks (forced, starved), slices, spare ms, overruns and the
longest slice.

### Loading

The dashboard's idle time (`guest_frame` → `bgsched_shell_frame`) loads at most one background
app every 2 s, into a free record with memory from the background pool (see "Memory map"). Apps installed later are picked up after a reboot (for now).

### Later: SMP

This all runs on the game's core between frames because the kernel is single-core today. Once
SMP lands, a dedicated core hosts the background ticks next to the planned network core: the
budget and parking stay, and the headroom rule goes away.

## Toasts

Code: `src/kernel/toast.c` / `toast.h`; host test `test/toast_host`.

- **The call:** `toast(const struct pin_toast *)` (rc8 proposal): title (NULL = the app's title),
  body, flags (`PIN_TOAST_HIGH`, `PIN_TOAST_NO_OPEN`), an icon slot (reserved: the app's own icon
  is used), and an **action**: `action_target` + `action_arg`. Microapps (the UI or the
  background tick) and shells may call it; games get `PIN_E_ACCES` for now. SDK:
  `pin_toast_post(title, body, flags, target, arg)`.
- **The OS draws it:** a 440x116 themed card (theme colours, the app's 64x64 icon or a lettered
  tile, title, two lines of body, "Home  Open" when it has an action), rendered **once** into a
  buffer on its own HVS overlay plane (slot 4, above everything, per-pixel alpha for the
  rounded corners). The game does nothing for it. While it slides in and out (250 ms each,
  quadratic ease) the kernel only moves the plane; it stays 4 s (6 s for `PIN_TOAST_HIGH`, with
  an accent edge). Top-right by default.
- **Cost:** one render per toast (logged: `toast: <id> "<title>" (drawn in N us)`) plus a plane
  position per frame while sliding. Icons are decoded and scaled at dashboard idle time
  (`toast_warm_icon`, one a second at most), never during a game.
- **Rules:**
  - per app, one shown per 10 s; more in that window are held and merged into one toast
    ("3 new: <latest body>", with the latest action) shown when the window ends. The system
    is not rate-limited;
  - nothing under Do Not Disturb or for a muted app; queue of 8;
  - none while the mini-dash, a screensaver or the recovery screen is up (a showing toast is
    hidden).
- **Config:** `sys:/system/config/notifications.json`, read on the dashboard (re-read every
  10 s there):

  ```json
  {"dnd": false, "muted": ["org.example.chat"], "position": "top-right"}
  ```

  `position`: `top-right`, `top-left`, `bottom-right`, `bottom-left`. 🟪D adds Settings ›
  Notifications to write it.
- **Timer demo:** a countdown's `micro_notify_at` firing posts a high-urgency toast "Countdown
  finished" with action self / `"alarm"`; the Timer opened from it starts on the countdown.

### Home / Guide on a toast (deep links)

Without a toast on screen, Home / Guide behaves exactly as before. With one:

| Action | Front program | What happens |
|---|---|---|
| `"self"` (microapps) | game or dashboard | the mini-dash opens (game paused) with the microapp on top, `argv[1] = "open=<arg>"` |
| a route (shells) | dashboard | `PIN_EV_OPEN_ROUTE` to the dashboard, which calls `route_take()` and goes there (`dashboard_open(route, arg)`, 🟪D) |
| a route | game | the normal mini-dash opens, with an **"Open in dashboard"** offer (🟫G, `toast_route_offer`); accepting calls `toast_route_accept()`, which suspends the game through the existing suspend flow; the dashboard gets the route when it is back |
| none / `PIN_TOAST_NO_OPEN` | any | normal Home |

System routes (`toast.h` `TT_*`): `library` [app id], `app` <app id>, `updates`, `downloads`
[id], `store` <app id>, `settings` [page]. Examples: "Install finished" → `app` / the app id;
"Update ready" → `updates`; "Download failed" → `downloads` / its id. Microapps can only use
`self`; any other target from them is treated as `self`.

## Interfaces for the other agents

- **🟧E, ABI** (`docs/modal-apps-abi.patch`; applies on top of `docs/screensaver-rc7-abi.patch`
  on SDK a3ad698). The patch adds:
  - `PIN_LAUNCH_MODAL 7` and `PIN_LAUNCH_MICRO 8`;
  - `struct pin_theme` (128 bytes) and its `PIN_TC_*` indices;
  - three table entries: `theme_get`, `micro_badge`, `micro_notify_at`. That takes the table
    from 98 to 101 entries.

  The kernel side is already written; wire the table to it:

  ```c
  .theme_get       = (int (*)(struct pin_theme *))guest_abi_theme_get,   /* same layout as struct guest_theme */
  .micro_badge     = guest_abi_micro_badge,
  .micro_notify_at = guest_abi_micro_notify_at,
  ```

  `guest.c` uses `PIN_LAUNCH_MODAL`/`PIN_LAUNCH_MICRO` once they exist, and 7/8 until then. Two
  hook lines in your `abi.c` (`fe005ba`):
  - `show_planes` calls `guest_present`;
  - `a_app_launch` calls `guest_modal_launch` for modal and micro apps, before the "hand over"
    path.
- **🟫G, mini-dash** (`sysui.c`), from `guest.h`:
  - `int guest_micro_list(struct guest_micro_info *out, int max)` returns id, title, badge count
    and badge text for each installed microapp. Show them as a list or tiles, with the badge.
  - `int guest_micro_open(const char *id, const unsigned char hid[8])` runs one. Call it from
    `sysui_overlay_frame` when the user picks it, passing your current HID report so the
    selecting key isn't delivered. It returns when the app is closed. Redraw your panel then.
  - Optional: `void sysui_notify(const char *app_id, const char *text)`. If you define it, the
    kernel calls it when a `micro_notify_at` alarm fires, for a toast or for a dot on the
    "Apps" entry.
  - The microapp window is centred over everything. If your panel should stay visible beside it,
    tell me where, and the window can be placed with `dst_x`/`dst_y`.
- **🟪D, dashboard:**
  1. `app_launch()` of a modal or micro app now **returns** (0) when the app has quit, instead of
     never returning. Treat it like the screensaver: on return, and on `PIN_EV_RESUMED`, carry
     on. Don't show "launching…" for these.
  2. Write `theme.json` as above from Settings › Theme.
  3. The Apps tab may badge modal apps (for example "Opens over the dashboard"); it doesn't have
     to.
- **Background ticks and toasts (rc8 additions, same patch):**
  - 🟧E: the patch now also adds `PIN_LAUNCH_BACKGROUND 9`, `PIN_EV_OPEN_ROUTE 41`, `struct
    pin_toast` + `PIN_TOAST_*`, and entries 101-103: `micro_background`, `toast`, `route_take`
    (table 104 entries). Wire the full table: `.toast = (int (*)(const struct pin_toast *))
    toast_abi` via a wrapper passing `P()`, `.route_take = toast_abi_route_take`,
    `.micro_background` = a stub returning `PIN_E_ACCES` (only `bgsched_get_abi`'s table has the
    real one). Until then guests get `guest_get_abi` (rc7 + these entries) and background
    instances `bgsched_get_abi`. New hook lines in your files: `abi.c` `show_planes` calls
    `bgsched_present(p)` first; `kernel.c` calls `bgsched_init()` before "init done";
    `boot.S` vector slot 5 branches to `bg_irq_entry`; `net/remote.c` `h_perf` appends
    `bgsched_perf_json` (weak).
  - 🟫G: in the mini-dash, when `toast_route_offer(title, route, arg)` returns 1, show
    "Open in dashboard: <title>" and call `toast_route_accept()` if it is picked. Optional:
    `sysui_notify` can stay as is (alarms now also toast).
  - 🟪D: Settings › Notifications (Do Not Disturb, per-app mute, position) writing
    `notifications.json`; on `PIN_EV_OPEN_ROUTE` call `route_take()` and
    `dashboard_open(route, arg)` for the routes above; post system toasts (install finished,
    update ready, download failed) with `toast()` and a route.
- **🟨C, store:** accept and serve `presentation` and `background` in app manifests, so the store can label
  "Mini-dash app". The chat push channel described above needs an API later.

## Measuring

`guest.c` logs these lines:

- `guest: <id> (modal|micro) first frame N us after the launch`
- `guest: <id> quit: window off N us after the quit, dashboard|mini-dash running again after M us (code c)`

The quit time runs from `sys_exit` or Home. Hardware numbers will be added here.

## Memory map

Window glass: `0x2D20_0000`..`0x2D9F_FFFF` (8 MB, `guest.c` `GUEST_GLASS_MEM_ADDR`; PLATFORM_PLAN.md 1a).


| Range | Size | What |
|---|---|---|
| `0xC000_0000`..`0xEBFF_FFFF` | 704 MB | shell slot (unchanged) |
| `0xEC00_0000`..`0xF9FF_FFFF` | 224 MB | guest slot: screensavers and modal apps, over the frozen shell (was 256 MB) |
| `0xFA00_0000`..`0xFBFF_FFFF` | 32 MB | micro slot: microapps over the mini-dash |
| `0x1400_0000`..`0x17FF_FFFF` | 64 MB | background program pool, low region |
| `0x3000_0000`..ARM RAM end (the firmware reports `0x3BF0_0000` with `gpu_mem=64`: whole granules to `0x3BBF_FFFF`) | 188 MB | background program pool, high region (never past `0x3C00_0000`) |

Background instances have no fixed slots. Up to 8 records (`SLOT_BG0`..) take their memory
from a pool of 4 MB granules over the two regions: 63 granules, 252 MB on the 4 GB Pi 400 (boot log: `bgsched: background pool 252 MB`). The
upper end is the ARM RAM end the firmware reports at boot, so a bigger `gpu_mem` shrinks the
pool and never collides. Each instance gets the size its manifest declares,
`"background_memory_mb"`: 32 by default, rounded up to 4 MB, at most 64. It gets one contiguous
range within one region.

When the pool or the records are full, an app that needs room evicts the least recently used
instances that aren't playing, buffering, in a media session or holding commands. Among the
ranges that would fit, the one whose most recently used victim is the oldest wins, then the one
with the fewest victims. A player is never evicted. Each eviction is logged:
`bgsched: <id> evicted (least recently used, not playing; <n> MB) to make room for <id> (<n> MB)`.
An evicted app is loaded again into free memory, or by evicting another only when its UI sends
it a command. `/v1/perf` `bg` shows each instance's `mem_mb` and the pool's `mb` / `free_mb`.

The 32 MB budget is a default for the user to confirm. The two examples use about 2 MB each,
mostly the canvas and the font atlas.
