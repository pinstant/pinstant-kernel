# Control hints (HNT1)

The kernel's half of the console's standard control hints; the whole
design is the SDK's docs/control-hints.md.

- `src/kernel/inputhint.c`: the device used last (keyboard, mouse, pad),
  that pad's kind and family and whether its face buttons are swapped
  (the Devices tab's button layout), and a generation, all in one 64-bit
  word. Fed by usbhid.c (a key going down; `input_note_used` for virtual
  devices), gamepad.c (a new press or a stick past the deadzone, with the
  pad's swap) and inputdev.c (a mouse click or wheel, or about 48 counts of
  travel). Host test: `python3 test/inputhint_host/run.py`.
- The HNT1 side table (`PIN_HINTS_ABI`, `struct pin_hints_api`, one call
  `input_hint`) is served to every program by `abi_get_abi` and to
  microapps by `guest_get_abi`. No ABI table entry was added.
- `src/kernel/pin_hints.c` / `pin_hints.h` are verbatim copies of the
  SDK's glyph code; the mini-dash (sysui_glyph.c) draws its hint rows with
  them and follows HNT1 (sysui_sys.c), exactly as the dashboard does.
  `test/test_pad_glyph_mirror.py` checks the dashboard's copy is the same.
