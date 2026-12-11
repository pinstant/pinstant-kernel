# Native OS text entry

Native PUI1 text requests always open an OS-owned overlay. The owner is paused
through the existing `sysui_overlay_open` loader hook. A connected USB or
Bluetooth keyboard starts with a compact text field. RB reveals the grid;
Down then A also selects it. Without a physical keyboard (virtual injection
excluded), or with FORCE_KEYBOARD, the grid opens immediately. A selects grid
keys, B/Esc cancels, Enter confirms; compact A confirms. Existing Wi-Fi entry
keeps its grid and password show/hide behavior.

Requests are copied into bounded OS buffers, initial text is limited to
`max_len` (0 means 127), and input uses the existing US ASCII keyboard layout.
There is one pending owner. Nested overlays return BUSY, including a microapp
already hosted in Home. Confirmed/cancelled results are single-use and owner
specific; another foreground owner can discard a stale completed result.
Home/overlay close and owner teardown cancel pending entry. Text/result and
rendered panel buffers are cleared on cancellation/close or consumption.
No application callback is stored. The ABI wrapper remains responsible for
foreground permission and app memory validation and teardown hook invocation.

Run `sh test/run_native_ui_text.sh` on a POSIX host (optionally
`CFLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer'`). It links actual
sysui, Wi-Fi, device registry, fonts and rendering sources. The host adapter
stands in for HVS/loader open/close; it does not prove physical controller,
Bluetooth keyboard, or GPU behavior. Native renders are written under
`build/sysui_native_*.ppm`. The PUI1 wire header is supplied by the root native
UI integration commit; this change does not own the ABI or build registration.
