# Mini-dash tabs for microapps (7.2): design note

Status (🟦A, 2026-12-12): **decided; phase 1 (pgl mini) built and host-tested, waiting for a console check.**
Kernel branch `minidash-tabs`, based on `minidash-glass` (85380b9, which is off main dd9b74d) because the GPU
path reuses its glass. The options analysis that led here is kept at the end ("Options considered").

## What the project owner asked for

A microapp can add its own tab to the **mini-dash** (the kernel overlay that Home opens over a game or the dashboard).

- Social gets the first tab.
- Jellyfin and DLNA share a "Media" tab.
- Optionally, these apps leave the mini-dash's Apps tab.

## Decisions (the project owner, 2026-12-12)

1. **Content model B:** the microapp itself runs in its tab.
2. **pgl mini first:** the mini-dash is drawn on the GPU in 7.2, with ~10 MB of GPU memory reserved at boot. The CPU renderer stays as the fallback whenever the GPU is busy or hung.
3. **Defaults accepted:**
   - app tabs are icon-only, with the title in the panel header, placed after Apps and before Status;
   - the Now Playing card stays docked on the other tabs;
   - Media shows recent items, favourites and an Open row;
   - Social, Jellyfin and DLNA leave the mini-dash Apps tab.
4. **Order:** the pgl-mini kernel renderer first, then tabs-as-microapp on top. Report the go/no-go on GPU sharing before the tab phase.

## Final design

### Phase 1: pgl mini, the mini-dash on the GPU (built)

**Files.**
- `src/kernel/mdg.h`, `mdg.c`: the frame builder. It's pure C, so it's host-tested.
- `mdg_be.h`: the back-end interface.
- `mdg_v3d.c`: the V3D back end.
- `test/mdg/mdg_soft.c`: the host's reference back end.
- `test/mdg/test_mdg.c`, `test/mdg/run.sh`: the tests.

**One set of primitives, two ways to draw them.** The drawing kit (`sysui_draw.c`) is unchanged for every other kernel surface (toasts, cards, the keyboard). The mini-dash panel's surface can carry a frame builder: `px == su_gpu_px`, with `su_gpu_rec` set. Each primitive then becomes textured quads instead of pixels:
- `su_fill`, `su_rrect`, `su_rrect_grad`;
- glyphs (`su_text`) and icons;
- pad-glyph shapes and text (`sysui_glyph.c`);
- the media triangles and the album art (`sysui_media.c`);
- the modal scrims (`su_dim`) and the glass backdrop (`su_backdrop`).

Code that used to write pixels itself now goes through `su_cov_*` (coverage), `su_img_*` (ARGB image), `su_dim` or `su_backdrop`, so both paths draw it. Nothing else in the pages changed.

**How quads are made:**
- **Two atlases, one shader** (pgl's TEX variant: texture times vertex colour, blending on):
  - the **mask atlas**, 1024x512, is white RGB with coverage in alpha, sampled nearest at 1:1, so it's exact. A white block at (0,0) serves every fill.
  - the **image atlas**, 512x512, is RGBA with a 1 px repeated border, sampled bilinear.
- **Masks** (glyphs, icons, corners) are cached by address when they're static data, otherwise by content.
- **Rounded rects are nine-sliced.** The four corners use one coverage mask per radius, computed with the CPU's own formula, so edges match exactly. The bands and the middle are plain quads. Gradients are vertex colours.
- **Glass:** the small blurred copy (`sg_build_small`, about 84x135) goes in the image atlas, and the GPU scales it up with the same mapping as the CPU's `sg_upscale`. The CPU keeps its full-size copy for fallback frames.
- **Batching:** consecutive quads with the same atlas and clip share one draw. A typical page is 1-3 draws.

**GPU memory.**
- `mdg_init()` runs right after `v3d_init()` at boot and takes one 10 MiB block from the V3D pool. It's never given back, and nothing in pgl mini ever frees a buffer (`v3d_bo_free` waits for the whole GPU to go idle).
- The block holds:

  | Item | Size |
  |---|---|
  | Two 640x1080 output frames | 5.3 MB |
  | Mask atlas | 2 MB |
  | Image atlas | 1 MB |
  | Vertices | 1 MB |
  | Control lists, shader records, tile memory, shader code | ~0.7 MB |

- A game that fills the pool can't starve the mini-dash.
- Screens taller than 1080 (the panel goes up to 1440) are drawn by the CPU.

**Sharing the GPU with the paused game.**
- `v3d.c` has one address space and one FIFO, with no per-process context. The mini-dash's job queues behind whatever the paused game, or its worker threads, already queued.
- The job is admitted with a 250 ms deadline, so the queue's watchdog resets a hung GPU. The frame then waits up to 30 ms.
- **When the job isn't finished in time** (`MDG_TIMEOUT`), the CPU draws that frame. The job stays pending, and pgl mini reports `MDG_BUSY`, so the CPU keeps drawing until the job ends; then the GPU takes over again.
- **When the FIFO is full** (the game has queued work), the result is `MDG_BUSY`: the CPU draws.
- **When a job fails** (fault, reset): CPU. After three failed jobs in a row, pgl mini stays off until reboot. The CPU never resets the GPU on its own account, so the game's GPU state is never disturbed by the mini-dash.
- **When the atlases overflow** (`MDG_FULL`): the CPU draws this frame, and both atlases start afresh for the next one.

**Presenting.** A GPU frame lands in one of the two output frames (XRGB, r/b swapped by the tile store, as pgl does for Quake). The panel plane is pointed at it. The next frame renders into the other one. CPU frames use the existing panel buffers. `sysui_panel()` returns whichever was drawn.

**Seeing what happened.** The log gets one line per mode change, so not every frame:
`sysui: panel GPU 4210us (gpu 12 cpu 1 busy 0 timeout 0 fail 0 full 0 max 6100us)`, or `panel CPU busy ...`.

`MDG=0 ./build.sh` builds a kernel that always uses the CPU, for A/B comparisons.

**What it does not do yet.** Animation (tab slides, the panel sliding in) and art scaled per frame on the GPU. The renderer makes these cheap now. They're listed as phase 3 so the 7.2 tabs don't wait on polish.

**Host evidence:**
- `test/mdg/run.sh`: every primitive drawn by the CPU and through the GPU path matches. The only differences are blend rounding: at most 3 steps, because the CPU divides by 256 where the GPU uses exact unorm. The test also covers:
  - batching: a page of rows plus text is 1 draw;
  - clipping;
  - the fallbacks: failed, timed out then busy until done, off after three failures.
- `test/sysui/run.sh` builds a second binary (`-DMDG_PARITY`) that draws **all 56 mini-dash screenshots** both ways (every page, light and dark themes, glass dark and light, media card states, modals) and compares them. All 56 match: at most 6 steps on the pad-glyph caps, where translucent layers stack, and 0 elsewhere beyond 3.
- The kernel image builds with `mdg.c` and `mdg_v3d.c` without warnings.

**Not yet verified (needs the console):**
- the trimmed control list renders on the real V3D: same packets as pgl's Quake path, but a new combination;
- the panel plane scans out from pool memory (Quake already does this for its frames);
- the 1024x512 and 512x512 UIF-tiled atlases;
- timing over a GPU game.

### Phase 2: tabs that run their microapp (B): 2a and 2b built, host-tested

**Manifest** (the same schema as the dashboard `microapp-tabs` branch's `tab`):

```json
"minidash_tab": { "id": "media", "title": "Media", "icon": "play", "compact": true },
"hide_from_apps": true
```

- **Shared ids:** apps with the same id share one tab.
- **Titles:** built-in titles win for `media` and `social`.
- **`compact`:** the app can lay itself out in the tab body. **Required** (the project owner, 2026-12-12): no downscaling, so only an app with a compact layout gets a tab. The kernel drops a `minidash_tab` without `"compact": true`, and `pinpkg` refuses it.
- **`pinpkg`** checks the fields.

**Strip:**
- App tabs are icon-only, placed after Apps and before Status. The focused tab's title shows in the panel header.
- LB/RB cycle through all tabs, as now.
- The gear swap for Settings stays.

**Tab body:**
- About 600 x 840 at 1080p: between the header and strip at the top, and the hints at the bottom. The docked Now Playing card isn't shown on a tab that hosts an app.
- **How an app learns it's in tab mode:** a launch flag plus the size, in the microapp's launch args, `tab=<id> w=<w> h=<h>`, read by a small SDK helper `pin_micro_tab(&info)`. This needs no new ABI slot. Apps lay out compactly in that rect.
- The kernel places the window in the body whatever `dst_x/y` the app asks for.
- **Apps without `compact`:** get no tab (decided: no downscaling). The placement still centres a smaller window and crops a bigger one, as a safety net.

**Running:**
- Entering the tab starts the microapp in SLOT_MICRO (`guest_micro_open_arg` with the tab args). While it runs, the mini-dash keeps drawing its chrome (header, strip, hints) from the micro's frame loop.
- **One opening, one warm app:** when the player moves to another tab, the app is paused (not scheduled, window hidden), not quit. Coming back is instant. It quits when the mini-dash closes, or when another tab's app needs the slot.
- **Cold start:** the body shows the app's icon, its name and a spinner until the first frame arrives (`G.first_seen`).
- **"Reuse the background instance"** (Jellyfin and DLNA run one for music): the background instance and the UI are separate programs in separate slots, so the background one can't simply become the UI. The fast path is the warm keep-alive above, plus the UI reading the background instance's state at start, which these apps already share. To measure in phase 2: Jellyfin's cold start to first frame on the Pi.

**Shared tab (Media: Jellyfin + DLNA):**
- A small chip row (icon plus name) at the top of the body chooses which app runs below.
- Switching quits one and starts the other (one micro slot), with the loading state in between.
- It remembers the last choice. The default is the one whose media session is playing.

**Input and focus:**
- **LB/RB:** always the kernel's (change tab).
- **Home:** the OS's only. It closes the mini-dash, which pauses or quits the hosted app.
- **Focus starts in the app body** when a tab is entered with A or Down from the strip. LB/RB land on the strip.
- **Back in the body** goes to the app first. When the app is at its root, it hands focus back to the strip: `pin_micro_tab_unfocus()`, a one-line SDK call. For apps without `compact`, Back always goes to the strip.
- **Back on the strip** closes the mini-dash, as now.
- **Hints:** the strip shows the kernel's hints, and the body shows the app's own.

**Apps:**
- **Social:** a compact layout showing friends online (the kernel already has `social_friends`) and recent chat. Picking one opens the conversation in place.
- Jellyfin and DLNA open directly into their library browsers. The Media tab shares the system player. The selected browser receives changes in focus and usable height and continues discovery while the selector has input. Down at the last row hands focus to playback controls and Up returns to the browser.
- The profile and clock share one line above the tabs. The active tab label serves as the heading. At 1080p the shared Media browser has 728 pixels of height with no player and 560 during playback. The docked player replaces the footer rule.
- All three get `minidash_tab` and `hide_from_apps` in their manifests.

**As built (2a + 2b):**
- **Manifest:** `games.c` reads `minidash_tab` into `game_info_t.mtab_*` and `hide_from_apps` (only honoured with a tab). A tab id that isn't `[a-z0-9_-]` means no tab; the package still installs. `guest_micro_list` carries the fields to the mini-dash.
- **Strip** — Every tab has an icon. Only the active tab includes a label. Up from the first content item focuses the strip. Left and Right change tabs here, and Down or Select enters the content. LB/RB and Q/E also change tabs from content, including a focused microapp. Shared tabs have a selector between the bar and the app. Up from a single app goes straight to the bar.
- **Title:** the tab's title is the body's heading, under the strip. Built-in titles win for `media` and `social`.
- **Selection and startup** — the full-width strip keeps its navigation hints in the footer. A shared tab has a second strip. Left and Right select an app and stop at either end. The last selection is remembered. Initially the active media player wins, then the first app.
- A newly visible selection requests `SYSUI_ACT_MICRO` once. A failed start allows a manual retry. The host supplies `tab=<id> w=<w> h=<h>` and displays a loading card until the first frame. Shared tabs leave focus on the selector. Single-app tabs focus the body immediately unless the user is navigating the tab bar.
- **Window placement:** `guest_present` places the window with `guest_tab_place`:
  - a smaller window is centred in the body;
  - a bigger one is cropped to its middle by offsetting the plane pointer (`hvs_set_guest` has no destination scaling, so cropping is how letterboxing works for now).
- **Parking (warm keep-alive):**
  - While a tab app has the input, the input route reserves Q/E and LB/RB (`legacy_input.steal`, masked from both events and pad state).
  - A press parks the app: `G.parked` makes `loader_overlay_active()` true again, so `abi.c`'s pump runs the ordinary mini-dash loop at the app's own pause point.
  - On a parked app's own tab its last window is shown; on any other tab it is hidden.
  - Down or confirm from the selector resumes the visible app in one step.
  - Opening another app (from a tab or from Apps) quits the parked one first. One micro slot: the outer overlay frame opens the next once the parked one has exited (`micro_after`).
  - The panel's other actions (Quit, Dashboard, power) also wait for the app to quit (`act_after`).
- **Open full app:** `request_quit(GUEST_REQUEST_TAB_FULL = 1 << 9)` (`pin_micro_tab_open_full()`). The tab app quits and the overlay frame opens it again as a plain microapp over the mini-dash.
- At the root, Back hands input to the strip with `pin_micro_tab_unfocus()`. Up does the same when the app has no higher control or list item. The window stays visible.
- **Home** quits the tab app and closes the mini-dash (`guest_home` sets `tab_close`). B on the strip closes the panel and quits the app.
- **Open points:**
  - keyboard users have no tab-switch key inside a tab app (Q/E would break text entry); they leave with Esc, which is the app's Back;
  - audio of a parked app is muted like any paused program;
  - the whole runtime path (parking, cropping, the first-frame redraw) is only checked on the console in phase 1b/2b.

## Phases

| Phase | What | State |
|---|---|---|
| 1 | pgl mini: renderer, primitives, boot reservation, jobs behind the paused game, CPU fallback, host parity tests | **built, host-tested** (branch `minidash-tabs`) |
| 1b | Console check: the mini-dash over the dashboard, over Doom (CPU game) and over Quake / a GL demo (GPU game); glass on and off; log lines; an A/B kernel with `MDG=0`; frame times | waiting for the network fix |
| 2a | Kernel: `minidash_tab` / `hide_from_apps` parse (`games.c`), icon tabs in the strip, the tab model, hiding from Apps; host tests | **built, host-tested** |
| 2b | Kernel: the hosted microapp (tab args, body placement, chrome drawn from the micro loop, LB/RB/Back/Home routing, loading state, warm keep-alive, Media switcher); host tests | **built, host-tested** (runtime parts need the console) |
| 2c | SDK: `pin_micro_tab()`, `pin_micro_tab_unfocus()`, docs, `pinpkg` checks | **built** (sdk `microapp-tabs` f1d2abe) |
| 2d | Apps: Social, Jellyfin and DLNA compact layouts and manifests | **Social built** (pilot, sdk 24e7fdb): compact home page (Recent chat, Online now, Requests, Open full app). On the Pi 2026-12-13 (tryboot): runs in its tab, Open full app works; in the tab it draws no rim or hints (sdk bccbb6e). **Jellyfin and DLNA built** (jellyfin ae50e6e, dlna d34eafe): one Media tab with both as chips; now playing, Previous / Play-pause / Next, Volume, Open full app |
| 3 | GPU extras: animated tab changes, panel slide-in, art scaled on the GPU | later |

## Options considered (before the decisions; kept for the record)

### How the mini-dash works today (kernel dd9b74d)

- **Tabs.** `sysui.c` has a fixed strip: `TAB_GAME, TAB_CONTEXT, TAB_APPS, TAB_STATUS, TAB_DEVICES, TAB_SETTINGS`.
  - The panel is 640 px wide (`SU_PW`). When space is short the strip already swaps Settings for a gear icon.
  - LB/RB, or Left/Right on the strip, cycle the tabs and skip ones that aren't present.
  - Hints come from `su_hints` (the HNT1 glyphs).
- **Context tab (PCT1, `context_tab.c`).** This is already a kernel-drawn tab whose content an app supplies:
  - The app publishes a snapshot of up to 16 rows of type INFO / ACTION / TOGGLE / CHOICE, each with a label and a value.
  - The kernel validates it, copies it, draws it, and owns focus, scrolling and Back.
  - When the player picks a row, the kernel queues one event, and the app collects it with `take()`.
  - **Limit:** only the *foreground game* may publish (`foreground()` check), and there is one owner at a time.
- **Now Playing (`sysui_media.c` + `media.c`).** A card docked at the bottom of every tab: art, title, artist, a seek bar and transport buttons.
  - It reads the OS media session (`media_get`). `media_get(app, ...)` can also read a specific app's session.
  - Jellyfin and DLNA drive it from their background ticks.
- **Microapps.**
  - Listed on the mini-dash Apps tab (`guest_micro_list`).
  - Opening one runs it nested in the mini-dash loop, in SLOT_MICRO (32 MB, one at a time), as a window over the panel.
  - Social's window is 760x560, which is wider than the panel.
  - Home closes the microapp and returns to the mini-dash.
- **Background instances (`bgsched.c`).** Social, Jellyfin and DLNA each run a background tick.
  - The tick gets about 2 ms every 10 frames and may not draw, read input or use files.
  - While the mini-dash is open, only background apps that are playing music, have media commands waiting, or are buffering get ticks (`music_only`).
- **Social data in the kernel.** `social.h` already holds the friend list that the Social background instance publishes (`social_friends`: name, online, game).
  - Recent chat is *not* in the kernel. Only the Social app has it.
- **Manifest.** The kernel's `games.c` parses `presentation` and `background`. It would parse the new tab fields in the same place.
- **minidash-glass** touches 25 files in the same area (`sysui.c`, `sysui_draw.c`, the sysui tests). The tabs work should stay a separate diff:
  - new files `sysui_apptab.c` and `apptab.c`;
  - small hooks in `sysui.c`'s tab enum, strip and dispatch.

### Manifest (as first proposed)

```json
"minidash_tab": { "id": "media", "title": "Media", "icon": "play" },
"hide_from_apps": true
```

- **Shared tabs.** Apps with the same id share one tab.
- **Titles.** Built-in names win for known ids (`media`, `social`). Other ids take the title from the earliest-installed app.
- **Icon.** It matters here: a 640 px strip needs icon tabs.
- **`hide_from_apps`** takes the app off the mini-dash Apps tab. It needs a tab.
- **Checks.** `pinpkg` checks the fields, the same way the dashboard branch checks `tab`.

### Options for a tab's content

### A. The app publishes a description and the kernel draws it (recommended)

This generalises PCT1 into a new ABI, PMT1. A background instance, or the microapp's UI instance, publishes a snapshot for its tab id at any time from its tick:

- **Rows** (as PCT1, plus a few additions):
  - INFO / ACTION / TOGGLE / CHOICE;
  - a SECTION header;
  - an optional small picture per row (for example a 48x48 avatar or cover), copied by the kernel with a per-tab memory cap;
  - a BADGE value.
- **Actions.** They queue one event. The app collects it in its next tick.
  - While its tab is on screen, the owner gets ticks even when it isn't playing music. This is a one-line change to the `music_only` gate.
- **"Open <app>" row.** Every tab gets one. It runs the full microapp nested, as the Apps tab does today. Anything the rows can't show still has a home.
- **Built-in parts:**
  - **Media tab.** The existing Now Playing card *moves into* the tab, bigger. A chip switcher picks between the Jellyfin and DLNA sessions (`media_get(app, ...)` per app).
    - Below it go the active app's published rows, such as Jellyfin's recent albums, playlists and favourites, or DLNA's servers and recent folders.
    - Opening a row plays it, or opens the app at that place (`open=` arg).
    - The small docked card stays on the other tabs.
  - **Social tab.** "Friends online" is drawn from the kernel's `social_friends` (name, online, game), so it works even before the app publishes anything.
    - Social publishes "Recent chats" rows (name plus last message). Picking one opens Social at that conversation (`open=conv=<id>`; the app already handles `pin_micro_open_arg`).
- **Pros:**
  - instant (no app start);
  - always consistent with the OS look, glass and hints;
  - works over any game;
  - costs the paused game nothing;
  - reuses the context tab's renderer and focus code.
- **Cons:**
  - apps are limited to rows; they can't use custom layouts;
  - deeper browsing (a whole Jellyfin library) means one level at a time, with each level a new snapshot after an action.
- **Cost:**

  | Area | Size | What |
  |---|---|---|
  | Kernel | ~800-1000 lines | manifest parse, tab model and strip with icon tabs and overflow, row and picture drawing, the PMT1 ABI entry and its validation, the tick gate, host tests in `test/sysui_test.c` plus a PCT-style UI test |
  | SDK | ~200 lines | `pin_minidash_tab.h`, docs, `pinpkg` checks |
  | Social | ~120 lines | publish recent chats |
  | Jellyfin | ~150-250 lines | publish browse rows |
  | DLNA | ~150-250 lines | publish browse rows |

  About 3-4 agent sessions, host tests first.

### B. The tab hosts the microapp itself

Selecting the tab starts the microapp nested, the way it starts today, with its window placed in the panel's content area. The kernel takes LB/RB away from the microapp to leave the tab.

- **Pros:** the full app UI, and little new ABI (a "tab mode" launch flag and window rect).
- **Cons:**
  - a cold start every time the tab is entered, since there is one 32 MB micro slot. Switching apps on a shared tab restarts too;
  - each app needs a compact 600 px layout. Social is 760x560 today;
  - Jellyfin and DLNA would show their own UIs, not one Media tab;
  - flicker and latency on a 1.8 GHz Pi.
- **Cost:** kernel ~300-400 lines, plus a compact layout in every app (~200-400 lines each).

### C. The background instance renders into a kernel surface while the mini-dash is open

- **Not recommended.** Background instances have no graphics or input by design, and only 2 ms slices.
- It would need a GPU or pixel path and input routing into the background slot under a paused game. That is weeks of kernel work and risk for little gain over A.

### D. pgl (or a "pgl mini") in the kernel, drawing the mini-dash on the GPU

This is the project owner's suggestion. It isn't really a fourth content model. It decides **how the mini-dash is drawn**, while A, B and C decide **who supplies a tab's content**. So it pairs with A (the kernel draws the rows with GPU primitives) or with a draw-list variant of A, where apps send pgl-like commands instead of rows.

**What pgl is, and what the kernel already has:**

- pgl is the GL 1.x-style immediate-mode renderer (`GL/gl.h`) on the kernel's V3D driver. GLQuake uses it, and so does the dashboard through `ugfx` (`dashboard/src/ui/ui_gfx.c`, 1301 lines: textured quads, the atlas text, rounded rects, clip, glass).
- **The kernel already contains a pgl.** It's the older copy, in `kernel/src/pgl`:
  - `pgl.c` 613 lines, `pgl_v3d.c` 770, `pgl_soft.c` 195 (CPU back end), plus the generated `src/kernel/pgl_shaders.h` (1047).
  - It's built when `QUAKE=1`, and with `UI2=1` the kernel even compiles the dashboard's whole `src/ui` on top of it as the "GPU fallback dashboard" (`dash.c`).
- The SDK copy is newer and bigger: `pgl.c` 785, `pgl_v3d.c` 1157, `pgl_fx.c` 246 plus fx shaders 262 (blur, glow, portal ring), and `pgl_gpu.c`.
- **The kernel copy has no `pgl_fx`, so it has no GPU blur or glass.**
- The kernel copy is tied to the fallback/Quake world:
  - it uses the libc heap that `dash2_frame` puts at 0x40000000, and that's program memory once an app runs;
  - `quake_start` re-inits it;
  - `ui_suspend` frees every pgl object before a program starts;
  - it has a single render target fixed at `pgl_init`, and presents through `pgl_present_override`.
  
  So it isn't usable as-is while a game is loaded.

**A "pgl mini" for the mini-dash would need:**

- textured quads with bilinear filtering (icons, album art at any size);
- atlas text (the same atlas `ui_atlas.c` the kernel already links);
- rounded rects and shadows (`ugfx`'s rrect is quads plus a coverage texture, so no new shader);
- scissor clip;
- one-pass alpha blend into a 640 x ~1000 ARGB target shown on the existing `SYSUI_SLOT` HVS plane;
- optionally, the SDK's `pgl_fx` blur for glass.

Roughly 1.5-2k lines in the kernel: a trimmed `pgl.c`/`pgl_v3d.c` with no depth, fog, multitexture or GL state machine, plus the shader blobs, plus a small `ugfx`-like layer. Its memory must come from a **kernel-owned arena, not the libc heap**.

**Can the kernel use the GPU while a game holds it paused?** Mostly yes. The design already allows it:

- **No per-process GPU context.** `v3d.c` is a "mini DRM v3d": one MMU page table, one GPU address space (pool = `.gpumem` + the 256 MB arena 2), and one bounded FIFO of jobs that core 0 runs one at a time. Games reach it through ABI calls (`v3d_submit_cl_async_bos`, tickets). The kernel can submit its own jobs into the same FIFO with nothing to save or restore.
- **The paused game's jobs.** The overlay doesn't suspend the game, so its admitted jobs drain first. The first GPU mini-dash frame can wait up to one game frame, which is fine. The game's buffer objects stay resident.
- **Memory is the real catch.** A big GPU game can fill the pool. The mini-dash's buffers must be **reserved at boot**, about 8-12 MB: two render targets of 640x1000x4 ≈ 5 MB, tile state, atlas, art. If they were allocated when the overlay opens, a full pool would leave the mini-dash with nothing.
- **A wedged or faulting game job** blocks the FIFO, and Home is exactly the escape from a hung GPU game. The mini-dash **must keep the CPU `surf` renderer forever** as a fallback, used whenever the GPU is down, the FIFO doesn't drain within ~50 ms, or a mini-dash job faults. That means two renderers to keep looking the same. (`pgl_soft.c` doesn't help here: it's a slow GL rasteriser, not the mini-dash look.)
- **Resetting V3D** to recover from a mini-dash fault would also kill the game's GPU state. So a mini-dash fault must fall back to the CPU, never reset.

**What it buys:**

- **Smooth animation:** tab slides, focus moves, the panel sliding in, and album art scaled per frame. Today each change is a CPU redraw of the panel.
- **Art and icons at any size** with GPU filtering, and the same primitives as the dashboard, so the mini-dash and the dashboard can share drawing code (`ugfx`) and look identical.
- **Live glass is a smaller win than it sounds.** While the mini-dash is open the game is paused and presents nothing, so its frame is static. The minidash-glass branch's one-off CPU blur (`sysui_glass.c`, sampled from the HVS planes) already gives the same picture. Live blur only helps over moving content (a video or a background visualiser), and it would need the game's scanout buffer to be GPU-readable (pool memory), which isn't true for CPU-drawn games.
- **App tabs as draw lists** (D2): apps send validated commands (quad, text, rrect, image id, clip) instead of rows. That gives more freedom than A, but the kernel has to validate every command, the tabs stop looking consistent, and every app needs both a CPU and a GPU rendering. I don't recommend it for 7.2. A's rows plus SECTION, picture and badge can cover Social and Media.

**Cost and risk:**

- About 2k kernel lines plus 10-25 KB of shader blobs.
- A boot-time reservation of ~10 MB of GPU pool.
- A second mini-dash renderer to keep in step with the CPU one.
- New failure modes in the one UI that must always work: FIFO stalls, pool exhaustion, a fault while a game is paused.
- Roughly 2-3 sessions on its own, plus a console soak of overlay-over-GPU-game cases (Quake and the GL demos). Those console runs are slow right now.

**Recommendation for D:**

- **Not as part of 7.2's tabs.** Build A now, with the mini-dash's drawing behind a small primitive layer (`su_rect`/`su_rrect`/`su_text`/`su_image`/`su_clip`, most of which exist as `su_*` today). That way a GPU back end can slot in later without touching tab code.
- Then do "pgl mini" as its own project (7.3?), CPU fallback kept: a reserved pool slice, the trimmed pgl, and `pgl_fx` blur if live glass over video is wanted.
- Embedding the existing kernel pgl/UI2 as-is isn't viable while a game is loaded (heap, lifetime, no fx).

### Recommendation (superseded by the decisions above)

**A.** Media and Social become native-feeling tabs straight away. Media uses the built-in now-playing, and Social uses the kernel's friend list. Apps add rows, and an "Open" row covers anything deeper.

Suggested order of work:

1. Kernel: tab model, strip and Media tab (built-in now-playing plus session switcher), and hiding from the Apps tab.
2. Social tab: friend list plus PMT1 recent chats.
3. Jellyfin and DLNA browse rows.

Questions asked then (all answered, see Decisions):

1. **Content model:** A (rows the kernel draws, recommended), B (the microapp itself shown in the tab) or C?
2. **Strip:** the 640 px panel can't fit two more text tabs. Should app tabs be icon-only, using the manifest `icon`, with the title in the panel header? Where should they sit? My default is after Apps, before Status.
3. **Now Playing:** should the docked card stay on the other tabs once a Media tab exists? My default is yes.
4. **Browsing depth for Media in 7.2:** recent and favourites only, with "Open Jellyfin" for the rest, or full library browsing in the tab? My default is recent and favourites.
5. **Hiding:** do Jellyfin, DLNA and Social leave the mini-dash Apps tab? My default is yes, they're reachable through their tab's Open row.
6. **pgl in the kernel (D):** pick one.
   - (a) Recommended: A now on the CPU renderer behind a primitive layer, and "pgl mini" later as a separate project with the CPU path kept as a fallback.
   - (b) Do pgl mini first, so 7.2's tabs are GPU-drawn from day one (about +2-3 sessions plus console soak).
   - (c) Go further, with apps describing their tabs as pgl-like draw lists instead of rows.
7. **If D happens:** is ~10 MB of V3D pool reserved at boot for the mini-dash acceptable? It comes out of what big GPU games can use.
