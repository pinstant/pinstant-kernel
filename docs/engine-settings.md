# Engine settings

Status: built and host-tested; quick hardware test with fake-08 (see the
end).

An engine declares a few settings in its manifest; the mini-dash shows an
**Engine settings** row on its Game tab when the running engine has any;
the OS keeps the values per engine; the engine reads them through an
optional side table. The SDK side (manifest rules, helpers) is in the SDK's
`docs/making-an-engine.md`, "Engine settings".

## Pieces

| File | What |
|---|---|
| `engset.c`, `engset.h` | The manifest's `"settings"` (parse and validate), the values file, the running engine's set, the deferred save |
| `sysui_engset.c` | The page: one row per setting, the chooser for a choice |
| `sysui.c` | The Game tab's row (caps bit `SYSUI_CAN_ENGSET`), `sysui_engset_open()` |
| `loader.c` | `sysui_program_caps`: the bit, when the game slot runs an engine that declares settings |
| `abi.c` | The PES1 side table; `engset_poll()` in the pump; the live step while the page is open; `engset_unload()` at teardown |
| `pin_engine_settings.h` | PES1, the same file as the SDK's |

## The manifest

Up to 8 entries of `toggle`, `choice` (2-8 options) or `range` (integers,
at most 1000 steps). The rules are in `engset_parse_manifest` and the SDK's
`pinpkg.validate_engine_settings`; they must stay the same. If one entry
breaks a rule the loader logs `engset: <id>: settings[N]: ... (ignored)` and
the engine runs with no settings, rather than not at all.

The manifest is read from `<engine folder>/manifest.json` the first time the
engine's settings are needed: when the mini-dash opens over it, or when the
engine first calls PES1. Also after a resume from the card, where `start()`
does not run.

## The values file

`sys:/system/config/engine-settings/<engine id>.json`:

```json
{
  "version": 1,
  "values": {
    "scale": "fit",
    "volume": 7
  }
}
```

Toggles are JSON booleans, ranges numbers, choices strings. A value that
does not fit the manifest (an option that is gone, a number off a step) is
ignored and the default is used. It is written from the foreground pump
(`engset_poll`, the guards of `os_settings_poll`) after a change, and when
the engine's program is torn down. No system drive: the defaults, and
nothing is written.

## PES1

`get_abi(PIN_ENGINE_SETTINGS_ABI = 'PES1', size)`:

- `get(id, buf, len)`: the value as text, length or `PIN_E_NOENT`;
  `PIN_E_ACCES` unless the caller is the program in the game slot (an engine,
  or a game with `dynamic_resolution`, below) or an engine running a
  screensaver (read-only: its values as they were when it started; it cannot
  open the mini-dash).
- `generation()`: bumps on every change (0 for a screensaver).

An older OS does not serve the table (`abi: program asked for ABI ... not
served` in the log); the SDK helpers then return the manifest's defaults.
An older OS ignores the `settings` manifest key (games.c reads named keys
only).

## Dynamic resolution

`"dynamic_resolution": true` or `{"default": bool, "min": 25..100 by 5}` in a
manifest adds two standard settings after the declared ones: `dynres`
("Dynamic resolution", toggle, default off) and `dynres_min` ("Lowest
resolution (%)", range 25..100 step 5, default 50). Together with the
declared ones at most 8; declaring `dynres` / `dynres_min` as well, or a bad
value, makes the whole list invalid (as for any rule). `false` adds nothing.

A **game** with its own program (not an engine) may not declare `settings`,
but this key gives it the two standard ones: `engset_parse_manifest_ex(...,
ENGSET_GAME)` reads only the key, `engset_load_ex` loads them from the game's
folder, the values file is `<game id>.json`, and the mini-dash shows the
same Engine settings row and page. The SDK side (`pin_dynres.h`) and the
rules are in the SDK's docs/dynamic-resolution.md; the scale the program
reports (PDR1, `pin_dynres_abi.h`) shows in the performance overlay.

## Live changes

The mini-dash normally holds the game inside its present call until it
closes. While the Engine settings page is on top, `overlay_live()` in
`abi.c` treats the game like the owner of a live contextual tab: each pump
gives it one step of its main loop, with neutral input, workers paused and
audio muffled. A paused engine that keeps presenting (as fake-08 does) sees
the change and draws it behind the panel. Back on the Game tab, the game is
held again.

## Tests

- `python3 test/engset_host/run.py`: manifest rules, the values file,
  get / set / step, the generation, the save round trip.
- `sh test/sysui/run.sh`: the row, the page, the chooser, left / right,
  the save (`build/sysui_engset_*.ppm`).
