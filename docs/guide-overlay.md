# Guide overlay (GDO1)

Status: host-tested (`python test/guide_overlay_host/run.py`), branch
`guide-overlay` off OS 6 (252228b). Self-contained: one new plane, one pad
hook, one side table.

A text guide pinned to a game. While that game runs with nothing of the OS
over it, the OS draws the guide as a translucent side panel (560 x 960 at
1080p, right edge, or left with `PIN_GUIDE_LEFT`) and the game keeps running
and keeps its input. The Guides microapp (`org.pinstant.micro.guides`, SDK
`apps/micro/guides`) finds, downloads and pins guides from the mini-dash.

## Keys

Hold **Select** and press:

| Button | Does |
| --- | --- |
| Up / Down | scroll 3 rows |
| LB / RB | a page |
| Left / Right | previous / next section (`# ` heading) |
| Y | hide / show the panel (Select + Y; Y alone goes to the game) |

A button pressed while Select is held goes to the overlay and stays away from
the game until it is released (`guide_keys_filter`, `gamepad.c` `commit()`:
every consumer - events, pad state, player routing, legacy keys - sees the
filtered state). Select itself still reaches the game. A button already held
when Select goes down is not a combo. While the panel is hidden only Select + Y
is taken. Keyboards are not filtered (pads only, v1).

## When it shows

`guide_src_front()`: the game slot runs (`PROG_RUNNING`), its id is the one
the guide was pinned to, the mini-dash is closed, no microapp window is open
and launch artwork is not on screen. Anything else hides the plane (one store);
combos are passed through.

## Drawing

- HVS overlay slot 8 (`OV_GUIDE`, `NOV` 9), emitted right after the game's
  planes (and the live view), so guest windows, the debug log, the mini-dash,
  toasts, the notice, the performance overlay and the pointer stay above it.
  Composite screenshots include it.
- Painted by the CPU in `hvs.c` `build()` (like the performance overlay) only
  when something changed: pinning, a scroll, a section jump, show / hide.
  Double-buffered ARGB, plate at ~72 % so the game shows through, text opaque
  in the mini-dash's body font. ASCII only (other bytes draw as `?`).
- Header: the title and "n of m: <section>"; footer: the credit line (source
  and licence, given by the app) and the keys.

## GDO1 (`pin_guide.h`, `get_abi(PIN_GUIDE_ABI)`)

Only microapps get answers (`PIN_E_ACCES` otherwise); `guest_get_abi` hands
the table out.

| Entry | |
| --- | --- |
| `game(&g)` | the game under the mini-dash: id and the mini-dash's title. 1, or 0 none |
| `pin(&doc)` | copy the text (<= 384 KB, `\n` lines, `# ` sections, `## ` sub-headings) and pin it to `doc.game`, starting at `doc.line`; replaces any other guide |
| `unpin()` | |
| `where(&w)` | the pinned game, the line at the top (so the app can remember the reading position), shown, line count |

The text lives in kernel RAM until another guide is pinned or the console
restarts; nothing is written to the card by the kernel.

## Files

`guide_text.c/.h` (pure: line index, word wrap, scrolling, sections, the combo
filter), `guide_ov.c/.h` (state, paint, `guide_ov_prepare`, `guide_ov_pad`,
`guide_src_front`), `pin_guide.h` (ABI, same as the SDK's), hooks in `hvs.c`,
`gamepad.c` (weak), `abi.c`, `guest.c`.
