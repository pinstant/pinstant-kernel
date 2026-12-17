# Devices and assigned players

Home -> Devices lists connected controller, keyboard and mouse functions from
USB, Classic Bluetooth HID and virtual input. A opens the device actions;
Left/Right assigns Players 1 through 8 without changing its identity. Keyboard and mouse
can share one player, and multiple sources assigned to one player are merged.
The person icon carries the assigned player number at its bottom right.
Long names shorten to leave the icon visible. Open a device to see its ID,
vendor and product IDs when available, and automatic or manual assignment.

USB devices supply manufacturer and product names at connection time. The
registry keeps identity and settings independent of those names. If a device
supplies no usable name, its type and numeric IDs remain visible. A single
receiver can expose several functions with the same name. The second line
identifies each function, its connection state and its source. Saved Bluetooth
names remain visible while the device is offline. Virtual labels identify the
remote tools or owning application. Wired devices can disable/re-enable their
input function without detaching a composite device's other functions. Virtual
disconnect destroys that virtual input; its owner can create another.

Add Bluetooth device scans for nearby devices. Select one, choose Pair and
confirm. A passkey, when requested by a keyboard, appears only on screen.
Scanning alone does not authorize a different nearby device to pair. Saved
devices can reconnect/disconnect/forget; pending connections can be cancelled.
Requests are asynchronous with a 40-second connection timeout. Forgotten keys
are removed from the host store/controller and the stale recovery backup.
Controller names/addresses are public metadata; link keys and typed reports
never enter the device metadata or logs. Descriptor keyboard arrays, report
IDs, modifiers/NKRO and relative mouse reports are supported; boot fallback
selects the boot protocol only for a known single keyboard/mouse type. Unknown
exotic HID descriptors remain explicitly unsupported. These are Classic HID
paths; this change does not add a BLE/GATT transport.

Assignments and numeric registry IDs for physical sources persist in
sys:/system/config/input-devices.json. Settings I/O is deferred to the foreground
outside NET/FS/USB locks and retried after a failed write. USB identity uses
port topology + VID/PID + interface/function because the existing driver does
not expose serial numbers. Identical devices swapped at the same USB port
cannot be distinguished; Bluetooth uses its stable address. Virtual devices
are temporary and do not persist across their owner's exit. Reassignment and
overlay transitions suppress held controls until release/neutral, preventing
menu presses from appearing as a new press in the next player's game. Mouse
counters remain cumulative per player across reassignment/disconnect, and the
SDK discards overlay movement across pause/resume.

## What the list shows

Every row says what it is in words under its name, and is coloured to match.
The colour is never the only sign.

| State | Word | Background | Listed |
|---|---|---|---|
| Found by the scan, never paired | New | cyan tint | first, in the order found |
| An attempt is under way | Connecting | cyan tint | where it was |
| The last attempt failed | Couldn't connect | error tint (red) | second |
| Connected (USB, Bluetooth, virtual) | Connected | success tint (green) | third |
| Paired before, not connected now | Not connected | plain | last |
| Plugged in, input switched off | Input disabled | plain | stays with the connected ones |

The tints are the design system's cyan (`TK_CYAN`, added for this: the
system had no cyan, and Info is blue) and the theme's error and success
colours, in their light-theme text variants on a light theme, mixed into
the row colour (`su_mix`, 25 % on dark, 16 % on light; cyan a third on
dark, a quarter on light, to stay clear of the green), so both themes
keep their text contrast. The token is defined in the dashboard's
`design/pinstant-ds/tokens.json` and reaches both repos through the
generated `src/ui/ui_tokens.h`, which the superproject's contract check
compares: the kernel and dashboard commits that add it have to be pinned
together.

**Order.** New, failed, connected, known: new on top as asked; failed next
because they want attention; then what works; then what is merely
remembered. The sort is stable and has no other key: not signal strength,
not the order the stack happens to report. So a row moves only when its own
state changes, or when a new device is put above it. New devices are in the
order found, so a new row arrives under the earlier new ones and no new row
ever moves. The focus is kept by device, not by position: when rows arrive
above, it stays on the row the user was on.

**The scan button.** "Add Bluetooth device" is one row in one place. While
the scan runs (about 10 s; the chip's "inquiry complete", or 15 s at most)
its chevron is a spinner; afterwards it reads "Scan again". Pressing it
while it scans does not start another scan, because a new scan empties the
results, and the user would lose the rows just found under the cursor; the
line above says "Still scanning...". The panel redraws ten times a second
only while the spinner turns, into the back buffer (see "The Devices tab no
longer flashes"), and is still again when the scan ends.

**Failures.** The stack records why an attempt ended (`bt_host.fail`: the
HCI status of Connection Complete, Authentication Complete or Simple
Pairing Complete, or the disconnect reason if the link is lost during
set-up) and the manager adds its own two (40 s timeout; no free slot).
Opening a failed device shows "Couldn't connect", a plain sentence
(`su_bt_fail_text`), and the raw code small, above the actions:

| Codes | Sentence, in short |
|---|---|
| timeout (ours) | took too long; switch on, pairing mode |
| `0x04` `0x10` | did not answer; on, pairing mode, close by |
| `0x05` `0x17` `0x29` | pairing rejected or wrong PIN |
| `0x06` | the device no longer remembers this console; forget and pair again |
| `0x08` `0x22` `0x3E` | connection lost; range or battery |
| `0x07` `0x09` `0x0A` `0x0D`, no slot (ours) | too many devices |
| `0x0B` | already connecting |
| `0x0E` `0x0F` `0x18` `0x25` | the device refused |
| `0x13` `0x14` `0x15` | the device ended it or was switched off |
| `0x11` `0x1A` `0x37` | this type of device is not supported |
| anything else | pairing / the connection did not finish |

A device that was never paired offers "Try again" (and "Forget device",
which takes it off the list); a paired one keeps "Reconnect". Try again on
an unpaired device still asks for confirmation, like the first pairing.
"Never connected" means "no pairing is stored": a device that paired but
then failed its HID set-up counts as known.

**When "failed" clears.** On a new attempt for that device (at once, so the
row reads Connecting), when it connects (also if it connects by itself),
and on Forget. It survives a new scan and leaving the tab. It is kept in
memory only (eight devices, the oldest dropped): after a restart the
failure is stale, and a paired device is simply "Not connected", an
unpaired one is not listed until the next scan finds it.

**Only one list.** The dashboard has no device list of its own (Settings
has none; nothing in the dashboard sources mentions Bluetooth), so there
was nothing to change there.

### The Bluetooth pairing flow, step by step (read from the code)

| Step | Before | Now |
|---|---|---|
| Scan pressed | a line of text | spinner in the button |
| Pad found | appended at the bottom, looks like any other row | at the top, blue, "New" |
| Its name arrives later | row renamed | the same (the row does not move) |
| Pair, confirm | text "Connecting to the selected device..." only; the row unchanged | row reads "Connecting" |
| It connects | row gains a player | green, "Connected", moves to the connected rows, focus goes with it |
| It fails or times out | a line of text that the next notice replaces; **the row went back to looking like an untouched nearby device, and nothing recorded the failure** | red, "Couldn't connect", reason on opening it |
| Scan ends | nothing said so | "Scan again", "Scan finished..." |
| The focused row | **drawn black** (the focus ring's gap fill covered the row) | keeps its colour |

The two in bold were real defects. Not verified on hardware: whether a
Switch Pro Controller, which often drops the first link after pairing and
calls back, shows a short red "Couldn't connect" before it turns green (if
it reconnects by itself the failure clears, by the rule above).

## Game input

The old pin_pad_* APIs keep physical slots 0..3 and existing event IDs: pads are
slot+1, merged keyboard 0 and merged mouse 0x80. The 32-byte pin_pad_state layout
is unchanged; reserved _pad[0] reports assigned player 1..8 and _pad[1] the stable
registryID (zero on older kernels). Low-level input_pad accepts physical slots
0..7 on the new kernel. Public PIN_PAD_SLOTS stays 4 for source compatibility;
PIN_INPUT_PLAYERS is 8 for the new assigned-player APIs. No ABI minor15 is
invented: the appended input_player entry 150 belongs to SDK release rc15.

Games using the new runtime call pin_input_update once/frame, then read
pin_player_* with a zero-based player 0..7. The runtime refreshes all 8 snapshots
and derives keyboard/pad/mouse press/release edges and relative mouse deltas.
For example:

```c
pin_input_update();
for (int player=0;player<PIN_INPUT_PLAYERS;player++) {
    if (!pin_player_connected(player)) continue;
    if (pin_player_pad_pressed(player,PIN_PAD_A) ||
        pin_player_key_pressed(player,PIN_KEY_SPACE)) jump(player);
    aim(player,pin_player_mouse_dx(player),pin_player_mouse_dy(player));
}
```

The new accessor is foreground-only and denied to background/non-front apps
or while an overlay owns input. It does not expose global keyboard state to
background applications. On older kernels the SDK keeps the legacy first 4
physical-pad mapping and merged keyboard for Player 1. Existing games do not
gain new game rules merely by installing this kernel; the new API gives games
a real 8-player input path while preserving their old input interface.

## Evidence and hardware scope

`test/input_devices/run.sh` exercises production registry+real 8-pad decoder,
settings across separate process reboots with reversed enumeration order,
Bluetooth HID descriptor/boot/composite paths with 20,000 malformed fixtures,
and asynchronous management/secret-free metadata/timeout/PIN expiry/playerLED
packets. The existing full Home harness tests actions and renders Devices,
long names/Player 8, scan/pair confirmation, passkey and forget confirmation.
The SDK production-runtime test covers 8 players, shared keyboard/mouse, edges,
mouse deltas, denial/lifecycle transitions and older-kernel fallback. Host
sanitizers and target builds do not substitute for physical Bluetooth K/M,
radio latency, controller indicators or simultaneous 8-device hardware tests.


## Touchpad pointer audit follow-up

The DS4 adapter/pointer path was replayed with a valid second-finger sample:
first finger inactive, second finger moving, actual Bluetooth normalization,
touch decoder and pointer service. The pointer moved normally. Assignment does
not gate this mouse path. Manifest touchpad=app deliberately suppresses it;
Home overlays deliberately hide pointer rendering and discard queued game mouse
events. Thus neither a visible click nor a hidden Home pointer proves that a
controller is supplying touch coordinates.

Two independent source issues are corrected: a DS4 touchpad click no longer
hides the same pointer it just pressed (app-owned touch and other pad buttons
retain normal auto-hide); and all declared touch-history samples are processed
in wire order, with USB capacity3/Bluetooth capacity4. Zero samples preserve the
last contact rather than inventing a lift; overdeclared/truncated history is
rejected. Inactive finger data never fabricates motion. Foreground manifest
policy remains published once and read atomically under input locks.

The record counts/layout and processing order follow the upstream Linux
[hid-playstation driver](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-playstation.c).
The actual third-party controller's missing glide remains a hardware/report
question until both full contact records are captured; these fixes do not claim
to manufacture coordinates from click-only/inactive input.

## Button hints in the mini-dash

The mini-dash (`src/kernel/sysui*.c`) shows the dashboard's own key caps and
pad glyphs, for the input used last. The dashboard is the reference; the
kernel's copy is `src/kernel/sysui_glyph.c`, which draws the same shapes with
the same measurements, design tokens and atlas text (`UI_FONT_KEY`,
`UI_FONT_CAPTION`, the cross icon) from the shared UI assets.

- **Which set shows.** `input_last_device()` (what the dashboard reads through
  the ABI), then, each frame the panel is open, the moment the other device is
  used: a key or pad button going down, or the left stick past 20000. Guide
  does not count. A keyboard shows key caps. A pad shows its family's glyphs:
  PlayStation (`PAD_KIND_PS4`, `PAD_KIND_PS5`), Nintendo (`PAD_KIND_SWITCH`),
  and the Xbox set for every other pad, generic HID pads included.
  The record is written in `gamepad_report`, the one call every real pad's
  reports go through, so a Bluetooth pad counts exactly as a USB one (it used
  to be written on the USB path only).
- **Only the start of a deliberate use switches the set** (`su_follow_input`,
  `su_stick_pushed`): a key or button going down, or the stick pushed past
  20000, which then counts as held until it is back under 12000. A held
  key, a held or trembling stick, an idle stick's drift, and mouse or
  touchpad movement switch nothing, so the bar cannot flicker between sets.
- **The panel is double-buffered** (`sysui.c panel_at`; the two buffers sit in a fixed range outside the
  kernel image, PLATFORM_PLAN.md 1a, and are cleared before the first use): a redraw goes into
  the buffer that is not on screen and the plane is then pointed at it. The
  Devices tab used to redraw ten times a second into the buffer being
  scanned out, which showed as flashing, worst near the top. It now redraws
  only when something it shows changes (`su_devices_sig`: names, kind,
  source, state, player, the line above the list).
- **Nintendo pads** are decoded by position (`gamepad.c dec_switch`): the
  bottom button confirms and the right one cancels, as on every other pad, so
  the hints read B for confirm and A for cancel.
- **Writing a hint row.** `su_hints(s, "[A|Enter] Select [B|Esc] Back")`: each
  hint is `[pad|keys] Label`. `pad` is `A B X Y` (the south, east, west and
  north face buttons), `LR` (both bumpers), `LB`, `RB`, `VIEW`, or the text of
  a key cap; `keys` is one or more key caps separated by spaces; `<>` is the
  left-right arrows cap. An empty side leaves the hint out for that device.
  The spacing is the dashboard's (10 px glyph to label, 36 px between hints)
  and closes up only when a row would not fit the 640 px panel.
- **Keeping in step.** `SU_GLYPH_MIRROR_SHA256` in `sysui_glyph.c` is the hash
  of the dashboard source it mirrors. `python test/test_pad_glyph_mirror.py`
  fails when the dashboard's hint bar or pad families change; bring the kernel
  copy in line and run it with `--update`. `test/pad_glyphs/` builds contact
  sheets of the two side by side.

## Hardware tests for the Devices list (not run)

1. Open Devices. Rows: green "Connected" for what is plugged in or paired
   and on; plain "Not connected" for a paired pad that is off. Nothing
   flashes.
2. Press Add Bluetooth device. A spinner turns in the button for about ten
   seconds, then "Scan again". Press the button while it spins: the line
   above says "Still scanning", the found rows stay.
3. Put a Pro Controller in pairing mode during the scan. It appears at the
   top, blue, "New". Move the focus to another row first: it must stay on
   that row when the pad appears.
4. Pair it. "Connecting", then green with a player number, the focus still
   on it. Note whether it shows red for a moment on the way.
5. Failure: start pairing, then switch the pad off (or walk away). Within
   40 s the row is red, "Couldn't connect". Open it: a sentence, a small
   code line, "Try again" and "Forget device". Send the code line if the
   sentence does not fit what happened.
6. Try again with the pad in pairing mode: green.
7. A paired pad that is off: Reconnect. After the timeout it is red and the
   action still reads "Reconnect". Switch it on and press a button: it
   connects and the red goes.
8. Forget on a red, never-paired row: the row goes.
9. Restart: no red rows.
10. Both themes: the three tints and the words are readable.
