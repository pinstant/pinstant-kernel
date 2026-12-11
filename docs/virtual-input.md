# Virtual input devices

Status: design + first implementation (🟥F), host-tested, not yet on hardware.

- Kernel: `src/kernel/vinput.c` / `vinput.h`, virtual pads in `src/kernel/gamepad.c`, the remote
  endpoints in `src/net/remote.c`.
- Host test: `test/vinput_host`.
- ABI: an rc proposal for 🟧E (`docs/virtual-input-abi.patch`).
- SDK: `include/pinstant/pin_vinput.h`, `pinctl pad` / `pinctl release`.

GPL-2.0 (this project); the SDK side is MIT.

## What the user asked for

"if we are going to consider things like streaming the console etc, then having an API layer that
allows "apps" to push keypresses, mouse movements and gamepad things makes a lot of sense."

A privileged program or a system service creates a **virtual keyboard, mouse or gamepad**,
pushes events into it, and destroys it. Everything downstream treats it like a USB device.

Users:

- **pinctl / the remote tools:** `pinctl pad` drives a real virtual pad instead of mapping
  buttons to keyboard keys. Button hints then switch to pad glyphs, which 🟪D couldn't test
  before.
- **The stream server's remote input** (⬜H, `docs/stream-server.md`): one virtual pad per remote
  player, plus a keyboard and mouse.
- **A Bluetooth input service**, if Bluetooth runs as a separate service program.
- Later, accessibility and macro apps.

## One path for everything

A virtual device enters the input stack at the **same point** a USB device does, so every rule
downstream applies unchanged:

| Kind | Enters at | So it gets |
|---|---|---|
| keyboard | the merged boot report in `usbhid.c` (today's `usbhid_inject`, now fed by every virtual keyboard merged together) | `poll_input` → evq key events, held-key state (`kbd_key_held`, `input_keys`), the kernel UI keys (`kbd_poll`), Home short/long press (`homekey.c`), F3 / Ctrl+Alt+Del rules, the screensaver idle reset |
| gamepad | a **slot in `gamepad.c`**, like a USB pad (`gamepad_attach_virtual`, `gamepad_set_state`) | the same change detection, jitter filter and trigger rules as `gamepad_report`; `PIN_EV_PAD_*`, `input_pad`, `gamepad_keys` for the kernel UI, Guide counted (never an app event), hold-Guide = dashboard, `DEVICE_ADDED/REMOVED` |
| mouse | the front program's event queue as `PIN_EV_MOUSE_MOVE` / `_BUTTON` / `_WHEEL` (there is no USB mouse driver yet; when there is, it uses the same function) | the evq's coalescing of moves, the screensaver idle reset |

- **`input_last_device`** (button hints): a virtual key press makes the keyboard the last
  device, and a virtual pad press (or a stick past the deadzone) makes it the pad of that kind.
  The rule is the same one `usbhid.c` uses for USB pads. It needs one small hook in 🟧E's
  `usbhid.c`, `input_note_used(dev, kind)`; see "Requests".
- **The app watcher** (🟦A) is not affected. Its heartbeat is the program's own progress, not
  input.
- **Telling them apart** (optional for games): `PIN_EV_DEVICE_ADDED` has `value` =
  `PIN_DEV_SOURCE_*`:
  - 0 for USB;
  - 1 for virtual;
  - 2 reserved for Bluetooth.

  `struct pin_pad_state` gets `source` in its first reserved halfword. Games that don't care see
  nothing new.

## The API

```c
/* rc proposal (docs/virtual-input-abi.patch), permission "input.inject" */
#define PIN_VDEV_KEYBOARD 1
#define PIN_VDEV_MOUSE    2
#define PIN_VDEV_PAD      3
struct pin_vdev_desc {
    uint32_t size;
    uint32_t type;          /* PIN_VDEV_* */
    uint32_t pad_kind;      /* PIN_PAD_KIND_* for pads (hint glyphs follow it); 0 = Xbox One */
    int32_t  player;        /* pads: slot 0..3 wanted, -1 = first free */
    const char *name;       /* shown in the "virtual input active" indicator, <= 31 bytes */
};
#define PIN_VEV_KEY          1   /* code = HID usage (page 7, incl. modifiers 0xE0..0xE7), value = 1 down / 0 up */
#define PIN_VEV_MOUSE_MOVE   2   /* value = dx, value2 = dy (relative) */
#define PIN_VEV_MOUSE_BUTTON 3   /* code = 0 left, 1 right, 2 middle, value = down */
#define PIN_VEV_MOUSE_WHEEL  4   /* value = vertical clicks, value2 = horizontal */
#define PIN_VEV_PAD_BUTTON   5   /* code = PIN_PAD_* (GUIDE allowed), value = down */
#define PIN_VEV_PAD_AXIS     6   /* code = PIN_PAD_AXIS_*, value as PIN_EV_PAD_AXIS */
struct pin_vev { uint16_t type, code; int32_t value, value2; };
int (*vinput_create)(const struct pin_vdev_desc *d);         /* handle > 0, or PIN_E_ACCES / _BUSY / _INVAL */
int (*vinput_push)(int h, const struct pin_vev *ev, uint32_t n); /* events applied (rate-limited), < 0 error */
int (*vinput_release)(int h);                                 /* everything held goes up */
int (*vinput_destroy)(int h);                                 /* release, then remove (pads: DEVICE_REMOVED) */
```

- A batch is applied in order, at once: a pad state = its buttons + axes in one push.
- `PIN_EV_MOUSE_WHEEL 7` is a new event type, and `struct pin_mouse_state` +
  `input_mouse(...)` are a later batch, when there is a real mouse.
- SDK: `include/pinstant/pin_vinput.h`, header-only. It calls by table position until
  `pin_abi.h` has the entries, like `pin_micro.h`. The Rust mirror is in
  `rust/pinstant-sys` / `rust/pinstant` (🟧E's crates; the types and a safe `VirtualDevice`
  wrapper are proposed in the patch notes).

## Security

- **Permission `input.inject`** (`PIN_PERM_INPUT_INJECT`, bit 5). Only shells and apps whose
  package carries it **and** that the store's admin approved (the store already holds packages
  with permissions for approval, 🟨C). pinpkg accepts it only for `type: app` / shell. Games
  never get it. The kernel's own users (the remote tools) are a built-in owner, "remote".
- **Indicator:** while any virtual device exists, `vinput_active(names, n)` lists them (owner,
  type, name). The mini-dash (🟫G) and the dashboard (🟪D, through `sys_info` / an event) show a
  small "Remote input: <name>" chip.
- **Home / Guide from a virtual device behave normally:** a streamed player must be able to
  pause. The mini-dash always offers **Revoke**: `vinput_revoke_all()` destroys every virtual
  device and refuses new ones from the same owners until they restart (the remote owner until
  its next connection).
- **Rate limit** per device: a token bucket of 1000 events/s with a burst of 256. Excess events
  are dropped, counted and logged once a second at most. Pad axis events are coalesced by
  nature, since a push sets the state.
- **Limits:**
  - 4 devices per owner and 8 in all;
  - pads share the 4 pad slots with USB pads; a full house returns `PIN_E_BUSY`.
- **Nothing sticks:**
  - when the owner exits, crashes, is force-closed by the watcher or is suspended, all its
    devices are released (every held key and button goes up) and destroyed (`loader_run_prog`
    calls `vinput_owner_gone`);
  - the remote owner's devices are released when nothing has been sent to them for 15 s (longer
    than pinctl's longest hold, 10 s), and destroyed after 60 s idle;
  - programs' devices never time out: a stream client that stops sending calls
    `vinput_release` itself.
- **Logging:** create, destroy, revoke and drop counts are logged. Key codes and typed text
  never are (as in `usbhid.c`).

## Multiple pads: player slots

`player` picks the pad slot (0 to 3 = player 1 to 4). The stream server asks for one per remote
player. A local USB pad that arrives later takes the next free slot, as today. If the slot is
taken, create fails with `PIN_E_BUSY` unless `player` is -1.

## pinctl and the remote endpoints (with 🟩B, `src/net/remote.c`)

- `POST /v1/input/pad {button, action, hold_ms}` now drives a **remote-owned virtual pad**
  (created on first use, Xbox One unless `kind` is given: `xbox360`, `xboxone`, `ps4`, `ps5`,
  `switch`, `generic`). It no longer maps buttons to keyboard keys.
- New: `POST /v1/input/pad {axis: "lx", value: -32768..32767}` for sticks and triggers.
- Later, if scripts need it: `POST /v1/input/vdev {type, kind, player}` → `{handle}`, `POST
  /v1/input/vdev/<h> {events: [...]}`, `DELETE /v1/input/vdev/<h>`, and a remote mouse.
- `POST /v1/input/key` feeds a remote-owned virtual keyboard (same report path as before; it now
  also makes the keyboard the last-used device).
- Triggers (`lt`, `rt`) are pushed as axes (full travel / rest), since the pad layer derives the
  LT/RT buttons from them.
- `POST /v1/input/release` releases every remote-owned device.
- pinctl: `pinctl pad a`, `pinctl pad --kind ps5 a`, `pinctl pad lx -32768`, `pinctl release`.

## The stream server (⬜H)

`docs/stream-server.md` doesn't exist yet. This is what I expect it to need; ⬜H to confirm:

- **A pad per remote player**, with the controller's real kind, so hints match the remote
  player's controller: `pad_kind` from its client; `player` to keep seats stable.
- **Keyboard and mouse** for apps and PC-style games: relative mouse (the stream client sends
  deltas); absolute positioning is a later flag if a pointer UI needs it.
- **Batching:** one `vinput_push` per network packet; latency is one pause point of the
  foreground (at most a frame today, and on core 0's 1 ms loop after SMP stage 2).
- **Disconnect:** `vinput_release` at once when a client drops (nothing sticks), and
  `vinput_destroy` when the seat is given up.

## Tests

- `test/vinput_host`: the pure part:
  - keyboard report merging (several keyboards, modifiers, 6-key rollover);
  - the rate limiter;
  - owner limits;
  - release-on-exit producing all the ups;
  - pad state from a batch;
  - player-slot choice.
- `test/gamepad` (existing) plus virtual pads: the same events as a USB pad given the same
  state; detach releases held buttons.
- On hardware, in my slot:
  - `pinctl pad --kind ps5 a`: the dashboard's hints switch to PlayStation glyphs, and a game
    responds;
  - a held virtual Guide over 600 ms brings up the dashboard;
  - stop the remote client: everything is released.

## Requests

- **🟧E:**
  1. merge the ABI patch (append-only), and put entries 104 to 107 in the main table in `abi.c`
     (guests and background instances already have them, through `gtab`/`bg_table`);
  2. review the flagged hooks I added in your files:
     - `usbhid.c`: `input_note_used`, 1 line;
     - `abi.c`: `abi_event_push_ex` with `value2`, which `event_push_dev` now calls;
  3. `"input.inject"` in `sysboot.c`'s `perm_bit` (`games.c` already parses it);
  4. `source` in `a_input_pad` (`gamepad_source(slot)`). `DEVICE_ADDED`'s `value` already
     carries it;
  5. the Rust mirror in your crates (sketch in the patch).
- **🟩B:** review the `remote.c` endpoint changes above (I made them so the hardware test can
  run).
- **🟫G:** the "Remote input" chip and Revoke in the mini-dash (`vinput_active`,
  `vinput_revoke_all`).
- **🟪D:** the chip on the dashboard.
- **🟨C:** `input.inject` as an approval-only permission on the store.
- **⬜H:** confirm the stream server's needs above.
