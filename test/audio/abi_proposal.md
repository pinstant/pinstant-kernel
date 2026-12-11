# ABI proposal: audio + gamepads (🟥F → 🟧E, for ABI 1.0 pre-freeze)

The kernel side is written to this proposal (`src/kernel/abi.c` audio entries,
`src/kernel/audio.c`, `src/kernel/gamepad.c`). Owner of `pin_abi.h`: 🟧E.

## Audio: keep the four v1 entries, define their semantics

No new table entries are needed for audio. The existing push API stays as is:

| entry | semantics |
|---|---|
| `audio_open(cfg)` | One stream per app. `cfg->format` must be `PIN_AUDIO_S16` (interleaved, native-endian s16). `channels` 1 or 2. `rate` any 4000..192000 Hz; the kernel resamples (linear) to the 48 kHz stereo HDMI output, so `rate` is returned unchanged. `buffer_frames` = queue size wanted (frames at `rate`); the kernel clamps it to 256..16384 and writes back what it gives. A second `audio_open` without `audio_close` reconfigures (queued audio is dropped). Returns 0, `PIN_E_INVAL`, or `PIN_E_NOSYS` if the console has no audio output (no HDMI audio, DVI sink): games must cope. |
| `audio_write(frames, count)` | Queue up to `count` frames; returns frames taken (0 when full, never blocks). |
| `audio_queued()` | Frames (at `rate`) still waiting to be played. Feed to keep this between ~1 and ~3 frames' worth (e.g. 1600..4800 at 48 kHz). |
| `audio_close()` | Stop and drop the queue. Also done by the kernel at exit. |

Kernel behaviour the SDK can rely on:
- Output: HDMI0, 48 kHz, 16-bit stereo, ~32 ms hardware lead, refilled by a 2 ms timer interrupt (100 ms if the timer is off: the frame loop alone pumps only every ~50 ms on the Pi and stalls 300+ ms on game launch); the stream
  queue is mixed with system sounds (overlay clicks etc.) by the kernel.
- While the system overlay is open (`PIN_EV_PAUSED` .. `PIN_EV_RESUMED`) the
  kernel mutes the output with a 5 ms ramp; the queue is kept and resumes.
- Underrun = silence (never a stutter loop), so a long load is just a gap.
- Volume is a system setting (master); there is no per-app volume entry.
- Engines (Atari 2600 ⬜H, Doom 🟫G) should mix in the SDK and push one
  stream at their native rate (e.g. 31440 Hz for the TIA, 11025 for Doom).

Optional later append (not needed for 1.0): `audio_set_volume(uint32_t vol_0_256)`.

## Gamepads

### Event codes (existing `PIN_EV_PAD_BUTTON` / `PIN_EV_PAD_AXIS`)

`pin_event.device` = pad slot + 1 (1..4; 0 stays "any keyboard").
`PIN_EV_DEVICE_ADDED` / `REMOVED`: `device` = slot + 1, `code` = `PIN_PAD_KIND_*`.

```c
/* PIN_EV_PAD_BUTTON: code = PIN_PAD_*, value = 1 down / 0 up */
#define PIN_PAD_A          0     /* bottom face button (Cross on PlayStation) */
#define PIN_PAD_B          1     /* right  (Circle) */
#define PIN_PAD_X          2     /* left   (Square) */
#define PIN_PAD_Y          3     /* top    (Triangle) */
#define PIN_PAD_LB         4
#define PIN_PAD_RB         5
#define PIN_PAD_BACK       6     /* View / Share / Select / Minus */
#define PIN_PAD_START      7     /* Menu / Options / Start / Plus */
#define PIN_PAD_LS         8     /* left stick click */
#define PIN_PAD_RS         9
#define PIN_PAD_UP         10
#define PIN_PAD_DOWN       11
#define PIN_PAD_LEFT       12
#define PIN_PAD_RIGHT      13
#define PIN_PAD_LT         14    /* digital: trigger past 50% (also an axis) */
#define PIN_PAD_RT         15
#define PIN_PAD_MISC       16    /* Share (Xbox Series), touchpad click (DS4/DS5), Capture (Switch) */
#define PIN_PAD_GUIDE      17    /* never delivered to apps: opens the system overlay */
/* PIN_EV_PAD_AXIS: code = PIN_PAD_AXIS_*, value = -32768..32767 (sticks, +Y = down)
 * or 0..32767 (triggers). Deadzone is NOT applied by the kernel. */
#define PIN_PAD_AXIS_LX    0
#define PIN_PAD_AXIS_LY    1
#define PIN_PAD_AXIS_RX    2
#define PIN_PAD_AXIS_RY    3
#define PIN_PAD_AXIS_LT    4
#define PIN_PAD_AXIS_RT    5
#define PIN_PAD_AXES       6

#define PIN_PAD_KIND_GENERIC  1  /* HID gamepad/joystick, mapped from its report descriptor */
#define PIN_PAD_KIND_XBOX360  2
#define PIN_PAD_KIND_XBOXONE  3  /* One / Series (GIP) */
#define PIN_PAD_KIND_PS4      4
#define PIN_PAD_KIND_PS5      5
#define PIN_PAD_KIND_SWITCH   6  /* Switch Pro / 8BitDo in Switch mode */
```

Axis events are sent only when the value changes (raw, before any deadzone),
at most once per kernel poll per axis.

### New entry (append): state polling

```c
struct pin_pad_state {
    uint32_t buttons;            /* bit PIN_PAD_* (GUIDE never set) */
    int16_t  axis[PIN_PAD_AXES]; /* as the AXIS events */
    uint16_t kind;               /* PIN_PAD_KIND_*, 0 = no pad in this slot */
    uint16_t vid, pid;           /* USB ids */
    uint16_t _pad[3];
};                               /* 32 bytes */
int (*input_pad)(uint32_t slot, struct pin_pad_state *out);   /* slot 0..3; 0 = ok (kind 0 if empty), PIN_E_INVAL */
```

Optional later: `input_pad_rumble(slot, low, high, ms)`, `input_pad_led(slot, rgb)`.

### Mapping rules (kernel)
- Xbox 360 (XInput, vendor class 0xFF/0x5D/0x01), Xbox One/Series (GIP,
  0xFF/0x47/0xD0, kernel sends the power-on packet), DualShock 4,
  DualSense, Switch Pro, and any HID class device whose report descriptor
  has Generic Desktop Joystick/Gamepad usage (buttons in descriptor order
  → A,B,X,Y,LB,RB,LT,RT,BACK,START,LS,RS,GUIDE; hat → d-pad; X/Y → left
  stick, Z/Rz or Rx/Ry → right stick).
- Up to 4 pads, slots assigned in plug order, a freed slot is reused.
- Guide/PS/Home → the system overlay (like keyboard Home, HID 0x4A).
- The kernel's own UI (built-in dashboard, overlay) also gets pads as
  keys: d-pad/left stick → arrows, A → Enter, B → Esc, Start → Enter,
  Back → Tab. An SDK shell should map `PIN_EV_PAD_*` the same way.
