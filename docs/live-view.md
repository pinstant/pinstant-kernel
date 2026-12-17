# Live view: a game's last picture

What the kernel keeps of a game when it is frozen, and how the shell uses it.
The shell's side is the PLV1 side table (`pin_live_view.h`; the SDK's
`docs/live-view.md` is the contract). This file is the kernel's side.

Status: built and host-tested. **Nothing here has run on a console yet.** The
list of what to confirm on hardware is at the end.

## Pieces

| File | What it does |
|---|---|
| `still.c/.h` | Pure: the still file's header, checksum, and the area-average downscale to 960x540 |
| `liveview.c/.h` | The frame and still held in memory, the still file beside a snapshot |
| `hvsview.c/.h` | Pure: maps a set of planes into a rectangle and writes their display-list words, PPF or TPZ |
| `hvs.c` | The view set: a second set of planes under or over the front program's planes |
| `abi.c` | The PLV1 table, served to `SLOT_SHELL` only |
| `launch_cover.c` | Resume shows the last picture until the game's first frame |

## At a freeze

`loader_run_prog`, `PROG_SUSPENDED` branch, before the display is released:

1. `liveview_capture(suspend_key(p), abi_display_owned(p))` composites the
   game's planes into one 1920x1080 XRGB frame (`hvs_hold_compose`) and
   downscales it to the 960x540 still. A game frozen behind its launch cover,
   or with video-only (YUV) planes, has no picture of its own: what is held
   of the same game stays, another game's is dropped.
2. If the snapshot goes to the card (`suspend_persist`), a successful write
   is followed by `liveview_still_write(key)`. A failed still never fails the
   suspend; an older still of the game is removed so a stale picture cannot
   lie about where it resumes.

The frame and the still live in a fixed range outside the kernel image,
`0x12C0_0000..0x135F_FFFF` (10 MB, PLATFORM_PLAN.md memory map): the frame at
the base, the still 8 MB in. One game's picture at a time.

## The still file

`/pinstant/suspend/<key>/still.pst`, written as `still.pst.pin-tmp` then renamed.

- 64-byte header `struct still_hdr`: magic `PINSTIL1`, version 1,
  `hdr_bytes`, width, height, format (XRGB8888), codec (0 raw, 1 one zstd
  frame), raw and stored byte counts, FNV-1a sum of the raw pixels, the source
  size, creation time.
- A reader accepts version 1 only, refuses a side over 1920, and checks the
  sum after unpacking. A damaged file is removed and reported as `PIN_E_IO`.
- It names nothing of the kernel that wrote it. A system update that makes
  the snapshot unusable leaves the still readable.
- `suspend_delete()` and a cloud import that replaces the snapshot remove it.

`app_suspend_list()` sets `PIN_SUSPEND_F_STILL` (bit 1 of `_reserved[0]`).

## Kept card art (`artcache.c`, OS 7)

A game whose manifest names no card, cover or hero art gets one picture kept
as its card art, at `/pinstant/art-cache/<id>/screenshot.pst` (the still
format above):

- **A clean quit** (it returned from `pin_main`, or saved and went after
  Home > Quit; not a crash, a kill or the watcher's Close): `loader.c` calls
  `artcache_game_quit()` while the game's planes are still the main planes.
  `liveview_grab_small()` composes them into the frame buffer and halves them
  into a malloc'd 960x540 copy (about the cost of a freeze's capture).
- **A suspend** that reached the card: `suspend.c` hands the still just made
  (from memory) to `artcache_game_suspended()`, so the picture stays after
  the snapshot is quit or dropped.

Near-black and near-flat pictures (a fade, a loading screen) are skipped
(`artcache_plain`). The first good picture is kept; a game that has one is
not captured again. The zstd pack and the card write are a background job,
one step at a time: core 0's chore loop (`chore_add("artcache")`), or the
frame path without one, like `snapdel.c`. One job at a time: a quit while one
is queued is captured next time. Uninstall removes the folder (`appmgr.c`).

The shell reads it with PLV1 `art_read` (appended to `pin_live_view_api`;
check `size` first), same contract as `still_read`. The dashboard shows it
after the manifest's art and before its placeholder.

## The view set (`hvs.c`)

A second set of planes, shown in a rectangle under or over the front
program's planes. Today its source is the one held frame; the code takes as
many planes as a program may have (`APP_PLANES_MAX`), so a running game's own planes can be the source later.

- `hvs_view_set(planes, n)` gives the planes as they would be full screen.
- `hvs_view_place(rect, alpha255, under)` maps them into `rect`; `rect = 0`
  hides them. It is applied by the next `build()`, so it changes on the same
  vblank as the caller's commit.
- `hvsview_map()` scales each plane's destination by `rect / screen`, keeps
  whole pixels, and picks the filter per axis: PPF down to 2/3 of the source,
  TPZ below that, to 1/16 at most. It fails (`HVSV_E_SMALL`, `HVSV_E_LBM`,
  `HVSV_E_RECT`) instead of writing a list the HVS cannot run.
- `hvs_view_min()` is the smallest rectangle; `info()` reports it with a 25 %
  margin.
- Display list: `SLOT_WORDS` is 400 (was 288). View planes take their line
  buffer memory from `VIEW_LBM_START` (40960) up, apart from the program's.
- `hvs_release_app()` composites view and program planes into the hold frame
  and ends the view, so nothing flickers when the shell goes.
- Screenshots (`capture`) include the view planes.

## Resume

`launch_cover_resume(p, id)` shows `liveview_cover(key)` full screen through
`hvs_present_scaled`: the frame in memory if it is that game's, else the
still from the card. Without either it falls back to the ordinary launch
cover. Used for a resume from memory and from the card.

## Sound

`a_live_audio()` forwards to `ax_owner_filter(owner, mode, ramp_ms)` when
`audio.h` defines `AX_HAS_OWNER_FILTER` (the mixer's side, another work
stream), else returns `PIN_E_NOSYS`.

## Tests

- `test/artcache_host/run.sh` (CC=clang on Windows): kept card art over FatFs
  on an in-memory card: plain frames refused, the quit writes nothing itself,
  the file and its pixels, games with art / not on screen / bad ids, the first
  picture stays, a suspend, uninstall (also of a queued or half-done job).

```sh
bash test/still_host/run.sh        # header, sum, downscale
bash test/hvs_view_host/run.sh     # mapping, filter choice, display-list words, limits
bash test/liveview_host/run.sh     # capture, write, read, delete, failed writes, damaged files
python3 test/liveview_host/test_claim.py     # the memory range is claimed and free
python3 test/liveview_host/test_header.py    # kernel and SDK headers match
bash test/launch_cover_host/run.sh # resume shows the picture
python3 test/capture_host/run.py   # screenshots include the view
python3 test/appthreads_host/test_loader_park.py   # a freezing game is captured
```

## To confirm on a console

None of this is proven on hardware.

1. **TPZ words.** `hvsview_tpz()` and the word order in `hvsview_words()`
   follow the VC4/VC6 HVS as Linux drives it (`vc4_plane.c`), written from
   memory of that driver. Shrink the view to 384x216 and look for a correct,
   stable picture. If it is wrong: the fallback is already there. Clear
   `PIN_LIVE_F_VIEW` in `a_live_info()` (or cap `HVSV_MAX_SHRINK` at 1) and
   the dashboard morphs the still instead.
2. **Line buffer memory.** `VIEW_LBM_START` and the sizes from
   `hvsview_lbm_words()` against a 1920-wide source with a second scaled
   plane on screen.
3. **Display list length.** 400 words per slot with a full set of program planes,
   a full set of view planes, overlays and the pointer.
4. **Per-pixel alpha.** The dashboard's ARGB plane over the view: straight
   alpha, no premultiply; edges of the rounded hole.
5. **The fixed range.** `0x12C0_0000` is mapped cacheable and nothing else
   uses it; the HVS reads the frame from there after `dcache_clean_range`.
6. **Timing.** `liveview_capture` (composite 1920x1080 + downscale) and the
   zstd still write add to the freeze; measure both.
7. **Resume.** The picture stays until the first frame, from memory and from
   the card, and after a restart.
