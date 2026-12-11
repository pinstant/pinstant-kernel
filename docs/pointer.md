# The OS mouse pointer

Status: first implementation (🟥F), host-tested; Pi test pending.

- Kernel: `src/kernel/pointer.c` / `.h` (the service) and `src/kernel/glassptr.c` / `.h` (the look).
- Host test: `test/glassptr_host` (renders test images).
- ABI: entries 112 to 115, in `docs/pointer-abi.patch` for 🟧E.
- SDK: `include/pinstant/pin_pointer.h`.

## What the user asked for

- "im not that keen on a mouse pointer for the dash - but apps might benefit, and games like quake
  deffo do." Then: a pointer in the dashboard too, hidden when a gamepad is used and after 5 s
  without movement.
- The look is "like the blobby mouse project i have on this computer? fairly large mouse, made of
  glass with refraction and frosting, its movement is jelly." That is the user's BlobbyMouse (MIT),
  whose renderer is ported here.

## Behaviour

- **Off by default.** A program turns it on with `pointer_show(1)`. It belongs to that program and
  shows only while that program is on screen. It hides under the mini-dash and goes away when the
  program exits.
- Games draw their own pointer or use relative mouse events (`PIN_EV_MOUSE_*`, which every program
  gets anyway).
- **Movement:** it follows every mouse, USB or virtual (`vinput.c` passes each mouse event to
  `pointer_mouse`), in 1920×1080 screen space. Mouse counts become pixels at `speed_pct` (100 =
  1:1), with no acceleration.
- **Auto-hide:**
  - after `idle_hide_ms` without movement (default 5000; 0 = never);
  - on a pad press or a stick moved past the deadzone (`PIN_POINTER_HIDE_ON_PAD`, default on);
  - on a key press (`PIN_POINTER_HIDE_ON_KEY`, default on).

  Any mouse movement or click brings it back where it was. When it is first turned on it stays
  hidden until the mouse moves.
- **Clicks:** apps get `PIN_EV_MOUSE_BUTTON` as before; `pointer_get` gives the position (and
  buttons) to hit-test against.

## The look (glassptr.c)

The look is a port of BlobbyMouse's `Renderer.cs`, tuned for a TV across a room:

- an arrow 96 px tall at 1080p by default (24–128 with `pointer_config` `height_px`);
- a thick glass lens that refracts what is under it (each colour channel by a slightly different
  amount);
- frost (a box blur of the background);
- a bevel and a specular highlight;
- a light inner rim and a dark outer rim, so it reads on any background;
- the TV look (`gloss`, not in BlobbyMouse): a fresnel glow at the edges, a diagonal glint streak
  and a broader highlight, so it reads as glass over the dashboard's dark, flat backgrounds too.
  Stronger refraction (2.8) and rims (0.6) and a lighter tint (0.05) than BlobbyMouse's defaults;
- a soft drop shadow;
- the **jelly bend**: the body lags behind motion and wobbles on a spring (K 220, D 10.5) while the
  tip stays exactly on the hotspot.

The arrow is drawn from its own polygon (4×4 supersampled). The music, drips and pointy modes are
left out (possible options later).

`PIN_POINTER_PLAIN` uses the frosted-only look. It is also the fallback when the frame under the
pointer can't be read.

## How it is drawn, and what it costs

Refraction needs the pixels under the pointer, so the pointer is not a fixed cursor image. At
every present (`bgsched_present`, at the start of `show_planes`), `pointer_present`:

1. reads the small region under the glass from the main plane on screen (about 115×150 px at
   96 px: the arrow plus the refraction reach plus the frost kernel). Each row is cleaned and
   invalidated first (`dc civac`), because GPU-written frames would otherwise be read stale;
2. frosts it (two box passes per axis on 16-bit R, G, B planes, loops the compiler vectorises)
   and renders the glass pixels from precomputed tables (refraction offsets, shading, rims);
3. the drop shadow is blurred once at init: glass and shadow form one layer whose alpha never
   changes, so at rest only the glass pixels are rewritten, already as straight-alpha ARGB. While
   it moves, the layer is bent (an inverse map, exact every 4th pixel and linear between, SWAR
   bilinear sampling), shadow included;
4. shows it as HVS overlay 5, which `hvs.c` now draws above everything, guest windows included.

The capture is the frame this present replaces, so the refraction is one frame old; at 60 fps
nobody can see that. If a program doesn't present for 25 ms, `pointer_tick` (at its pause points)
renders and refreshes the display list itself, so the pointer still moves over a static screen.

**Why the CPU rather than a GPU pass:**

- it works the same for every program: pgl/V3D frames, CPU-drawn shells, and Quake's scaled plane;
- it needs nothing from the app's GPU queue, so it can't stall or be stalled by it;
- it moves to core 0 unchanged in SMP stage 2, which makes it free for the app;
- the work is small: about 2,200 glass pixels at 96 px, a 115×150 blur, and a bent box of at
  most about 130×170 pixels.

A V3D pass would need a render-target round trip per frame for a 100-pixel sprite.

**Cost** (host x86, 96 px): about 0.12 ms at rest and 0.21 ms per bent frame (the first Pi
measurement, 58 px with the old pipeline, was 0.82 ms per render: roughly 6× the host). At rest it
re-renders at 15 Hz (the picture under it can still change); moving or changed, every frame.
`/v1/perf` → `bg.pointer` gives `avg_us` / `max_us` (per render) on the Pi; the target is under
0.3 ms on one core. Next if the Pi misses it: NEON intrinsics for the frost and the bend.

The cost is zero while the pointer is off or hidden.

## ABI (proposal, entries 112–115)

```c
#define PIN_POINTER_OFF 0
#define PIN_POINTER_ON  1
#define PIN_POINTER_HIDE_ON_PAD (1u << 0)   /* default on */
#define PIN_POINTER_HIDE_ON_KEY (1u << 1)   /* default on */
#define PIN_POINTER_NO_JELLY    (1u << 2)
#define PIN_POINTER_PLAIN       (1u << 3)   /* frosted only, no refraction */
struct pin_pointer_state  { int32_t x, y; uint32_t buttons, visible; uint32_t _pad[4]; };   /* 32 bytes */
struct pin_pointer_config { uint32_t size, flags, idle_hide_ms, speed_pct, height_px; uint32_t _pad[3]; };
int (*pointer_show)(uint32_t on);                        /* 112 */
int (*pointer_set_pos)(int32_t x, int32_t y);            /* 113: owner only; a jump, no jelly */
int (*pointer_get)(struct pin_pointer_state *out);       /* 114 */
int (*pointer_config)(const struct pin_pointer_config *c); /* 115: owner only, after pointer_show */
```

- Any program may use it: shells, apps, modal apps and microapps. Background ticks get
  `PIN_E_ACCES`.
- A new owner starts from the defaults (both hide flags, 5 s, 100 %, 96 px).
- Moves are 1:1 (times `speed_pct`), with no acceleration, for USB and virtual mice alike: `pinctl mouse move 100 0` moves it exactly 100 px.

### For the dashboard (🟪D)

```c
#include <pinstant/pin_pointer.h>
pin_pointer_show(1);                       /* defaults: hide on pad / key, 5 s idle */
/* each frame */
struct pin_pointer_state ps;
if (pin_pointer_get(&ps) == 0 && ps.visible) { /* hover: hit-test ps.x, ps.y */ }
/* PIN_EV_MOUSE_BUTTON code 0 value 1: click at ps.x, ps.y */
```

- Don't draw a pointer yourself. Don't move focus on mouse motion unless the pointer is visible.
- When it hides because of pad or key input, go back to the focus ring.

## Tests

- `test/glassptr_host`: renders over light, dark and busy backgrounds, and mid-swipe. It checks
  that the tip stays drawn on the hotspot, that the spring settles to rest, and that the
  frosted-only fallback renders. It writes PNGs, including a 2× strip like BlobbyMouse's
  `docs/glass-zoom.png`.
- On the Pi: the K400 moves the pointer on the dashboard (once 🟪D turns it on), then the
  `bg.pointer` cost; Quake mouse look (below).

## Quake

Both ports have mouse look: the SDK package `ports/quake` (what the dashboard launches) and the
built-in `src/quake`.

- Motion is raw and linear (no acceleration) through `sensitivity`, `m_yaw` and `m_pitch`.
- `+mlook` is on by default, as in modern source ports.
- `+strafe` and `lookstrafe` work as in id's drivers.
- Menus and the console ignore motion.

Default bindings, only where the player hasn't bound the key (or it still has id's stock
`default.cfg` binding):

- MOUSE1 `+attack`;
- MOUSE2 `+jump`;
- MOUSE3 `+forward`;
- wheel up / down `impulse 10` / `impulse 12` (next / previous weapon).

Keyboard and pad paths are unchanged.
