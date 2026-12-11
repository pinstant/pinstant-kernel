# The console Home button on keyboards

Status: built and host-tested; **not yet run on hardware**.

A controller has a Home / Guide button: a short press opens the mini-dash,
a hold goes to the dashboard. On a keyboard the only key that did this was
the editing **Home** key (HID keyboard page `0x4A`), which many small
keyboards only reach through an Fn chord. Which keys act as Home is now a
list, stored with the other OS settings.

## The built-in choices

All three are on by default. Mini-dash > Settings > **Home button keys**
lists them as toggles; one always stays on, so a keyboard can still open
the mini-dash.

| Choice | HID usage | How it acts |
|---|---|---|
| Windows key (Super, GUI; the raspberry key on a Pi 400) | keyboard page `0xE3`, `0xE7` | A **clean tap** only |
| Home key | keyboard page `0x4A` | Press and hold, as before; not while a text field of the mini-dash has the keyboard |
| House key | consumer page `0x0223` (AC Home) | Press and hold, like a pad's Guide button |

### The clean tap (`hometap.c`)

A tap is: the key goes down with nothing else held, nothing else is pressed
while it is down, and it comes up within 500 ms (`HOMETAP_MAX_MS`). It acts
on release and counts as a short Home press. A tap cannot become "hold for
the dashboard": that is what the mini-dash's Dashboard row and Y are for.

While a tap is still possible the key is **withheld** from everything else,
so a game or the shell never sees a clean tap at all. The moment it stops
being possible, the key is shown:

- another key or modifier goes down: the chord arrives whole, the modifier
  in the same report as the key, so Win+key shortcuts work as before;
- it is held past 500 ms: the system then sees it held (a game using it as a
  held modifier gets it 500 ms late, and no Home action happens on release).

The rule runs per keyboard on its 8-byte report, in `usbhid.c`
(`handle_kbd_report`), before the report reaches the merged keyboard state
or the per-device route games read. Bluetooth keyboards go through the same
function.

## What the keyboard path delivers

| | USB | Bluetooth |
|---|---|---|
| Keys and modifiers | The boot-protocol keyboard interface, as before (`usbhid.c setup_keyboard`) | The report descriptor's keyboard-page fields (`bt/bt_hid.c`), turned into a boot report |
| The GUI key | Modifier bits 3 and 7 | The same |
| Consumer keys (house, volume, transport) and system control (power, sleep, wake) | From the report descriptor of the device's other HID interfaces (`hidkeys.c`) | From the same descriptor as the keys (`hidkeys.c`) |

### Consumer and system-control keys (`hidkeys.c`)

These keys are never in the 8-byte boot report. A device describes them in
a HID report descriptor, in one of two places:

- **under their own report ID on the mouse interface.** Wireless receivers
  do this (keyboard on interface 0; mouse, consumer and system control on
  interface 1 with a report ID each). `setup_mouse` already reads that
  descriptor; it now also keeps the key fields, and reports with another ID
  than the mouse's go to the key decoder.
- **on an interface of their own.** Most keyboards with media keys, and the
  Pi 400's own keyboard, have a second HID interface for them. Any HID
  interface that is not the boot keyboard, a mouse or a pad is now asked
  for its report descriptor, and its interrupt endpoint is opened if the
  descriptor has any of the keys (`setup_keys`). Interfaces without them
  (vendor interfaces, for instance) are left alone as before.

The keyboard interface itself stays in boot protocol. If a descriptor
cannot be fetched or parsed, or is longer than 512 bytes, nothing changes
for that device: it is a boot keyboard as before, without these keys.

Not covered: a keyboard whose consumer keys are only in its boot keyboard
interface's report-protocol descriptor (no second interface). Supporting it
means running the keyboard itself in report protocol; that touches typing
on every keyboard and was left until it can be tried on hardware.

Over Bluetooth the same parser runs on the device's descriptor beside the
keyboard parser, and every input report is offered to both. A keyboard that
had to be put into boot protocol (its descriptor did not parse) has none.

What is decoded (`HK_*` in `hidkeys.h`):

| Key | Usage | Bound to |
|---|---|---|
| Home (house) | consumer `0x223` | the console's Home, if that choice is on (`homekey_usage`) |
| Volume up, down, mute | consumer `0xE9`, `0xEA`, `0xE2` | nothing |
| Play/pause, next, previous, stop | consumer `0xCD`, `0xB5`, `0xB6`, `0xB7` | nothing |
| Power, sleep, wake | generic desktop `0x81`, `0x82`, `0x83` | nothing |

"Nothing" means: the key's state and press count are kept
(`hidkeys_down(key)`, `hidkeys_presses(key)`, readable from any core) and
the periodic USB status line in the log counts them
(`keys: reports N; presses: home N, volume up N ...`), so a hardware test
can see what a keyboard really sends. Nothing acts on them. They are not
turned into the media session's commands (`media_send`), although the
boot-report media keys `0xE8` to `0xEB` are: that would be a new binding,
and volume has no OS control yet. Binding them is one call per key at the
place that reads them.

The parser reads device-supplied bytes in the kernel, so it is bounded for
any input and fuzzed: `python3 test/hidkeys_host/run.py` builds it with the
address and undefined-behaviour sanitizers and runs hand-made hostile
descriptors (items cut off, long items past the end, absurd sizes and
counts, push/pop abuse, 120 nested collections, zero-length fields, more
fields and usages than there is room for) and 200000 random and mutated
ones, each followed by random reports of every length from zero.

**The Pi 400's own keyboard and its power key.** Nothing in this code or
these docs records what it sends, and it was not captured. As far as is
known, Fn+F10 is seen first by the keyboard's own controller (a long press
cuts power in hardware), and a short press is sent to the host as system
control "power" on the second interface, which is what this parser decodes
as `HK_POWER`. That needs confirming on the console: press it and read the
`keys:` log line. It is deliberately bound to nothing (see
`docs/safe-stop.md`, "Power-off spike").

What programs receive for the GUI key: a game reads keys through the
per-device route (`inputdev_keyboard`), which carries the modifiers as
usages 224 to 231, so it has always seen the GUI key as `0xE3` / `0xE7`. The
shell gets `PIN_EV_KEY_DOWN` / `_UP` for it. With the Windows-key choice on,
both see it only when it is chorded or held past 500 ms; with it off,
exactly as before. The Home key (`0x4A`) was never delivered to anything;
with its choice off it is now an ordinary key for games and the shell.

Text fields: the kernel only knows about its own (the mini-dash's text
entry, which also serves native text entry). There the Home key is not the
console's Home. A text field drawn by the dashboard or an app is not
visible to the kernel, so Home still opens the mini-dash there.

## The file

`sys:/system/config/os-settings.json`, beside the overlay settings:

```json
"home_keys": [
  { "page": 7, "usage": 227, "mode": "tap" },
  { "page": 7, "usage": 231, "mode": "tap" },
  { "page": 7, "usage": 74, "mode": "press" },
  { "page": 12, "usage": 547, "mode": "press" }
]
```

No file, or a file without `home_keys`: the defaults. A list replaces the
defaults whole. Up to 8 entries; any page and usage is kept and written
back, so the format already holds a key the user defines.

**Later: user-defined keys.** The input path acts on the three built-in
choices only (`os_settings_home_key`). Capturing a key in Settings ("press
the key to use") would add its `{page, usage, mode}` to the list; the input
path then needs to match list entries rather than the three bits: a
keyboard-page usage is looked up in the report as `0x4A` is today, a
modifier uses the tap rule, a consumer usage comes through `homekey_usage`.

## Tests

`python3 test/hometap_host/run.py` (tap, chord, key already held, long
hold, both keys, choice off; defaults, an older file, toggles, the last-one
rule, round trip, user-defined usages), `python3 test/run_context_tab_ui.py`
(the chooser), `test/homekey_host` (short press and hold; the house key),
`python3 test/hidkeys_host/run.py` (the consumer / system key parser and its
fuzz).

## Hardware test list

Each on the dashboard, in a game, and in the mini-dash's Wi-Fi password field.

1. **Logitech K400+** (USB receiver): tap the Windows key: mini-dash opens,
   tap again closes. Win+E in the dashboard: no mini-dash. Hold it 2 s and
   release: nothing. Fn+Left (Home): opens; held: dashboard. Fn+F2 (house):
   opens; again closes; held: dashboard. The boot log should have a
   `keys: slot N interface 1 also carries N consumer / system key fields`
   line for the receiver (or `keys: slot N interface N: ...` if the keys
   are on their own interface). If the house key does nothing, send that
   log and the `mouse: desc` lines: they hold the receiver's descriptor.
   Volume and media keys: nothing happens, but the `keys:` status line
   counts them. Turn the House key choice off: it does nothing.
2. **Each Bluetooth keyboard**: the same, with whatever Fn chord gives Home.
3. **Pi 400 keyboard**: tap the raspberry key. Home (Fn+Left?) as before.
   Tap Fn+F10 (power) briefly: nothing happens; the `keys:` line shows
   whether `power` was counted (this answers what that key sends).
4. In a game that reads the keyboard (Quake): a tap must not reach the game;
   hold the Windows key 1 s: the game sees it held.
5. Typing fast with the Windows key brushed mid-word: no mini-dash.
6. In the Wi-Fi password field: Home does not close the panel; the Windows
   key tap does.
7. Settings > Home button keys: turn the Windows key off, tap it: nothing,
   and a game sees it at once. Turn two off: the third refuses. Restart:
   the choices are kept (`os-settings.json` has the list).
8. A second keyboard plugged in: a tap on either works; holding the Windows
   key on one while typing on the other is still a tap (the rule is per
   keyboard): note whether that feels right.
