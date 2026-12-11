# Bare-Metal Console OS for the Raspberry Pi 400 — Research

> Goal: a game-console OS that runs **directly on the hardware** (no Linux), with an
> **Xbox-One-style UI**, and that **doesn't occupy the SD slot** so the SD card can
> hold games.

---

## 1. What the Pi 400 actually is

The Pi 400 is not its own SoC — it's a **Raspberry Pi 4 board (BCM2711) built into a
keyboard**. That matters, because all the bare-metal work for "Pi 4" applies.

| Part | Detail |
|------|--------|
| CPU | Quad-core **Cortex-A72 @ 1.5 GHz, 64-bit (AArch64)** |
| GPU | **VideoCore VII** (closed-source firmware) + **V3D** 3D core |
| RAM | 4 GB LPDDR4 |
| Storage | **microSD slot** (no onboard eMMC on the 400 — eMMC is the Compute Module 4) |
| USB | 2× **USB 3.0** (blue) + 2× USB 2.0, plus the built-in keyboard |
| Net | Gigabit Ethernet, dual-band Wi-Fi, BT 5.0 |
| Display | 2× micro-HDMI (4K60), plus the keyboard's built-in... no, just HDMI out |
| Audio | 3.5 mm jack (PWM/I2S), HDMI audio |

**Key consequence:** the 400 boots from **microSD or USB** — there is *no* soldered
eMMC to hide the OS on. So "freeing the SD slot" is a real design constraint, and the
answer is **USB boot** (see §4).

---

## 2. How the Pi 4 boots (the part you must respect)

This is the crux of "bare metal, no Linux." The Pi 4 has a **two-stage bring-up** that
you can't skip:

1. **VideoCore (GPU) firmware runs first.** On power-up the BCM2711's ARM cores are
   *held in reset*; the VideoCore GPU boots, loads its own firmware, and only then
   releases the ARM cores. This is why even a "bare metal" Pi OS still ships a
   `start.elf` / `fixup.dat` + a `config.txt` on a FAT32 `boot` partition.
2. **ARM core 0 starts** at `0x80000` (AArch64) and runs your code.

So "bare metal" on a Pi means:
- A tiny **FAT32 `boot` partition** holding `bootcode.bin`, `start.elf`, `fixup.dat`,
  `config.txt` (the GPU/bootloader side).
- Your **AArch64 kernel image** loaded at `0x80000`.
- You talk to the GPU **through the mailbox property interface** (a shared-memory
  mailbox at peripheral base `+0xB880`).

There are two ways to own the boot:

- **Stock firmware (`start.elf`) + `config.txt`** — simplest; the GPU firmware does
  the work, you just drop your kernel in. This is what the excellent
  [`sypstraw/rpi4-osdev`](https://github.com/sypstraw/rpi4-osdev) tutorial uses.
- **U-Boot or UEFI** — the Raspberry Pi now ships a **U-Boot** (`raspberryPi_U-Boot`)
  and a **UEFI** (`raspberrypi/uefi`) that can replace `start.elf`'s kernel-loading
  role, giving you a proper bootloader, boot menu, and **USB/NVMe boot ordering**.
  This is the cleanest path to booting from USB while keeping the SD free.

### Reference: `rpi4-osdev` (the best bare-metal Pi 4 tutorial)
[`sypstraw/rpi4-osdev`](https://github.com/sypstraw/rpi4-osdev) (rpi4os.com) is a
15-part, AArch64, no-Linux tutorial that builds up exactly the pieces we need:

| Part | What it proves |
|------|----------------|
| 1–3 | Boot, build, hello-world to UART |
| 4 | Mini-uart console |
| **5** | **Framebuffer via mailbox** (1920×1080, 32bpp) — *this is the UI surface* |
| 6 | Breakout (a real game) |
| 7–8 | Bluetooth (BLE) |
| 9 | **Sound via PWM** on the 3.5 mm jack |
| 10–11 | **Multicore / SMP** (spin-table to wake cores) |
| 12 | Ported a sprite/graphics toolkit (WGT) |
| 13 | **Interrupts** (timer IRQs, exception vectors) |
| 14 | SPI + Ethernet |
| 15 | TCP/IP + web server |

This is essentially a proven skeleton for our OS. The framebuffer code is short and
direct (mailbox `SET_PHYWH`/`SET_VIRTWH`/`SET_DEPTH`/`GET_FB` → you get a pointer to
GPU memory you blit into).

---

## 3. Talking to the hardware (the "no Linux" surface)

Everything a console UI needs, and how to reach it bare-metal:

### Display — mailbox framebuffer (2D)
- Allocate a framebuffer through the **mailbox property interface** → get a pointer
  into **GPU memory** (the `0x3FFFFFFF` mask converts GPU→ARM address).
- Blit pixels/rects directly. Perfect for an Xbox-style tile UI (2D, lots of rects,
  rounded tiles, a few sprites). No 3D needed for the shell itself.
- **Limit:** it's 2D blitting, not accelerated 2D. For a *UI shell* that's fine; for
  *games* you want the GPU.

### Display — V3D / 3D (for games & fancy UI)
- The **V3D** core is the 3D GPU. Linux drives it via the `v3d` DRM/KMS driver.
- Bare-metal options: **`lima`** (Mesa's open V3D driver, can run as a standalone
  userspace lib), or the closed **`start.elf`** path. For a first cut, do the UI on
  the 2D mailbox framebuffer and let *games* use a GPU path (or run games under a thin
  layer).

### Audio
- **3.5 mm jack:** PWM (rpi4-osdev part 9) or I2S — simple, works bare-metal.
- **HDMI audio:** harder (I2S/SPDIF to the VideoCore). Do the jack first.
- For a console, background music + SFX over the jack is a fine v1.

### Input
- **USB gamepads:** need **USB xHCI + HID** parsing. This is the most work of the
  whole project. Two routes:
  - Drive **xHCI** directly (real work, but doable; the Pi 4's USB3 controller is xHCI).
  - Or use the **built-in keyboard** (USB HID) for v1 navigation, add gamepad later.
- **Bluetooth gamepads:** BLE HID — rpi4-osdev part 7 shows the pattern.
- **Gamepad DB:** port the `SDL gamecontrollerdb` list so "Xbox One Controller" maps
  to A/B/X/Y etc.

### Storage / filesystem
- You'll want **FAT32/exFAT** (or ext4) on the SD for games. A small bare-metal
  FAT reader is standard (the rpi4-osdev series adds SD-card file access later).
- For USB boot, the OS image lives on the USB stick's partition.

### Multicore
- Use the **spin-table** to wake cores 1–3 (same protocol Linux uses). Offload audio
  DMA / input polling / UI animation to other cores.

---

## 4. Freeing the SD slot (the "Xbox One" storage model)

The user wants the SD slot for games. The Pi 400's boot order is:
**USB → microSD** (configurable). So:

**Recommended layout — boot from USB, games on SD:**
```
[USB stick / SSD]  ->  boot partition (FAT32: start.elf, config.txt)
                      + OS partition (your bare-metal kernel + UI, e.g. ext4/FAT)
[microSD card]     ->  /games  (FAT32/exFAT, the game library)
```
- Boot the OS from the **USB** port (a small 4–8 GB stick or an SSD via USB).
- The **SD card is then free** to hold the game library, exactly like the SD slot on a
  Switch/Steam Deck.
- Use **U-Boot/UEFI** (or `config.txt` `boot_order`) so the Pi 400 reliably picks the
  USB stick and falls back to SD if it's absent.

**Alternative — boot from SD, games on USB:**
- Simpler (SD is the natural boot device), but then the SD is *not* free. Games go on a
  USB drive/SSD. Fine if you don't mind a USB drive for games.

**Best of both:** a **USB SSD** as the "system + games" disk and leave the SD as a
secondary/backup. For a true console feel, a small **USB SSD** (NVMe-in-USB or SATA)
gives fast game loads and leaves the SD slot free for a swappable game card.

> Note: the Pi 400's USB 3.0 ports are on the *back* (the two blue ones), so a USB SSD
> or stick there is convenient and stays out of the way.

---

## 5. The Xbox-One-style UI (what to build)

The Xbox One dashboard is essentially:
- A **horizontal carousel of large tiles** (games), one focused, others dimmed.
- A **top bar** (profile, time, settings) and a **bottom info panel** (description,
  metadata for the focused tile).
- **Gamepad-driven**: D-pad/stick to move focus, A to launch, B to go back, Y for
  context, X for details. Smooth **eased transitions** between tiles.
- A **launch sequence**: press A → tile expands → hand off to the game → back.

Build it as a **2D scene graph** on top of the mailbox framebuffer:
- **Tiles** = rounded-rect sprites (pre-rendered or drawn), with a focus scale/blur.
- **Focus model** = a 1D (or 2D grid) index + eased animation (lerp/spring).
- **State machine**: `BOOT → DASHBOARD → TILES → LAUNCH → GAME → BACK`.
- **Input** = poll gamepad/keyboard each frame, map to "move / select / back".
- **Filesystem scan** = walk the SD `/games` dir, read a `game.json`/`game.ini` per
  entry (title, icon, emulator/core, args) → build the tile list.
- **Launch** = load the game (an emulator core or a native binary) into memory, run it,
  return to the dashboard when it exits.

This is very much like **EmulationStation** (the RetroPie UI) — which is a good
reference for the *structure* (scraped metadata, tile grid, launch an emulator), but
we'd render it ourselves on the framebuffer instead of on a Linux desktop.

---

## 6. Architecture options (pick a lane)

**Option A — Pure bare-metal (recommended for the "no Linux" purity)**
- AArch64 kernel + mailbox framebuffer + xHCI/HID + FAT reader + a 2D UI engine.
- Start from `rpi4-osdev` as the skeleton.
- Pros: truly no Linux, small, fast boot, full control.
- Cons: you own USB + audio + filesystem. Most work, but each piece is well-trodden.

**Option B — Bare-metal kernel + a thin "userland" (pragmatic)**
- Same as A, but structure it as kernel (framebuffer, input, FS) + a separate UI/game
  runtime. Lets you swap the UI without touching the kernel.

**Option C — FreeRTOS / a microkernel + framebuffer UI (middle ground)**
- Use **FreeRTOS** (or Zephyr) for tasks/timers/interrupts, drive the mailbox
  framebuffer, and build the UI on top. Less "pure" but far less OS plumbing to write.
- Good if you want to get a working UI fast and keep the "no Linux" claim.

**Option D — UEFI app (fastest to a working UI, least "bare metal")**
- Write the console UI as a **UEFI application** (the Pi's UEFI supports it). You get
  a framebuffer, basic input, and filesystem from UEFI, and skip most kernel work.
- Great for a v1 demo; less control for a full OS.

> My pick: **Option A/C hybrid** — a small bare-metal AArch64 kernel (framebuffer,
> spin-table multicore, interrupts) with a FreeRTOS-like task layer, USB HID input,
> FAT reader, and a 2D tile UI. Boot from USB via U-Boot so the SD stays free.

---

## 7. Suggested build order (MVP → full)

1. **Boot a bare-metal AArch64 kernel** from USB (rpi4-osdev parts 1–3). *Milestone:
   text on screen.*
2. **Mailbox framebuffer** at 1080p (part 5). *Milestone: draw a rectangle/tile.*
3. **Input** — built-in keyboard first, then USB HID gamepad (xHCI). *Milestone:
   move a tile with a gamepad.*
4. **Filesystem** — FAT32 reader; scan the SD `/games` dir. *Milestone: list games as
   tiles.*
5. **UI shell** — tile carousel + focus animation + top/bottom bars. *Milestone: an
   Xbox-like dashboard you can navigate.*
6. **Launch a game** — load + run one emulator/native game, return to dashboard.
7. **Audio** (PWM jack), **multicore** (SMP), **transitions/polish**.

---

## 8. Risks / gotchas

- **USB (xHCI) is the hard part.** Budget real time for gamepad input; the keyboard
  (also USB HID) is a good v1 fallback.
- **GPU is closed-source.** The 2D mailbox framebuffer is the safe path; V3D/3D for
  games is extra work (or run games under a thin layer).
- **Boot from USB needs the right firmware/U-Boot** and a `config.txt`/boot order so
  the 400 picks the USB stick. Test the fallback (no USB → SD) so you're not bricked.
- **The 400 has no eMMC** — so the OS *must* live on USB or SD. Plan the partition
  layout up front.
- **Audio over HDMI** is fiddly; use the 3.5 mm jack (PWM) first.
- **Thermals:** the 400 is fanless; a UI shell is light, but long emulator sessions
  may throttle. Keep the UI efficient.

---

## 9. Key references

- **`sypstraw/rpi4-osdev`** — the definitive AArch64 bare-metal Pi 4 tutorial
  (boot, framebuffer, sound, SMP, interrupts, SPI/eth). Start here.
  <https://github.com/sypstraw/rpi4-osdev> / <https://www.rpi4os.com/>
- **`raspberrypi/raspberryPi_U-Boot`** and **`raspberrypi/uefi`** — bootloaders for
  USB/NVMe boot + boot menu.
- **BCM2711 ARM Peripherals doc** — register reference (the "bible" for this project).
- **Mailbox property interface** — GPU/framebuffer control.
- **EmulationStation** (RetroPie) — structure reference for a tile-based game UI.
  <https://github.com/Aloha-My-Name/EmulationStation>
- **RetroPie** — how a Pi-based retro console is assembled (emulators + UI + storage).
  <https://github.com/RetroPie/RetroPie-Setup>
- **`lima`** (Mesa) — open V3D driver if you want GPU/3D for games.

---

## TL;DR recommendation

- **It's a Pi 4 (BCM2711) in a keyboard** — use all the Pi 4 bare-metal knowledge.
- **Boot from USB** (U-Boot/UEFI or `boot_order`) → **SD slot is free for games**.
- **UI = 2D tile carousel** on the **mailbox framebuffer** (1080p, 32bpp),
  gamepad-driven, with a top bar + bottom info panel (Xbox One style).
- **Start from `rpi4-osdev`** as the kernel skeleton; add USB HID input, a FAT reader,
  and a small 2D scene-graph UI.
- **Launch games** from the SD card (emulator cores or native binaries), return to the
  dashboard on exit.
- **Audio** via the 3.5 mm jack (PWM) first; **multicore** via the spin-table.
