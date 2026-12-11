# Pinstant Kernel

Bare-metal Raspberry Pi 4/400 firmware: drivers, scheduling, application loader, ABI implementation, media/audio, input, networking, storage, recovery and kernel-rendered system UI.

## Build independently

With LLVM (clang, LLD, llvm-objcopy) or Zig installed, run `UI2=0 bash build.sh`. The resulting `build/kernel8.img` can launch an installed dashboard shell, or boot into recovery if no usable shell exists. The optional embedded fallback uses the separate dashboard project: `UI2=1 PINSTANT_DASHBOARD_DIR=../dashboard bash build.sh`. The composition project pins matching revisions. Normal builds require no SDK source.

The SDK project owns public ABI definitions and tools. The dashboard project owns the shell, design masters and UI tests. Kernel `src/ui` contains only the shell contract mirror and generated system UI assets used by recovery/mini-dashboard, not the dashboard application. To regenerate boot graphics, set PINSTANT_DASHBOARD_DIR and run tools/make_boot_logo.py. For design changes regenerate the dashboard assets first, then synchronize the kernel mirrors through the composition project.

The marketplace server is a separate optional project. Legacy docs below preserve hardware development history; old references to design/, server/ or src/ui/ui.c describe the former combined repository. Do not use these notes as deployment instructions without checking the current project paths.

---

# Pi 400 Console OS — Animated Boot Logo

A bare-metal **AArch64** boot logo for the Raspberry Pi 4 / Pi 400. No Linux:
the moment you apply power, the VideoCore firmware loads `kernel8.img` at
`0x80000`, releases core 0 at EL2, and our kernel paints an animated logo onto
the mailbox framebuffer — a comet-tail spinner, a "PI 400 / CONSOLE OS" wordmark,
and a filling progress bar.

This is the first milestone on the path to the full Xbox-One-style console shell
(see `RESEARCH.md`).

Licence: GPL-2.0-or-later (see `LICENSE`, the GNU GPL version 2 text): our
own code may be used under version 2 of the GPL or, at your option, any later
version (user decision, 2026-12-06). Third-party code keeps its own licence.
A few of our files contain parts derived from GPL-2.0-only Linux code (listed
in `docs/licence-audit.md`, section 7) and stay GPL-2.0-only, so a kernel built
with them is, as a whole, distributable under GPL-2.0 only.

## Quake (GLQuake on the V3D GPU)

Press **Q** on the dashboard to play id Software's Quake (shareware episode),
drawn by the Pi's V3D 4.2 GPU through a small GL 1.1 subset (`src/pgl`) on our
own driver - no Linux, no Mesa at run time. 1280x720, HVS-scaled to 1080p,
60 fps. Controls: arrows or WASD move, Ctrl fire, Space (or E) jump, Enter/Esc
menus. Details, build flags and attribution: `QUAKE_PORT.md`.

Third-party code: Quake by id Software (GPL-2.0, `src/quake/`, headers kept);
the texture tiling and slice layout in `src/pgl/pgl_v3d.c` and the shader
binaries in `src/kernel/pgl_shaders.h` come from Mesa (MIT). Game data:
`data/quake/id1/pak0.pak`, the freely distributable Quake shareware data.
SD card stack (always built): FatFs R0.15a by ChaN (`src/fatfs/`, FatFs
licence, BSD-style), zstd 1.5.6 decoder (`src/lib/zstddeclib.c`, BSD,
Meta Platforms), stb_image 2.34 (`src/lib/stb_image.h`, MIT/public domain,
Sean Barrett). Details: `STORAGE.md`.
Network stack (always built): lwIP 2.2.1 (`src/net/lwip/`, BSD-3, Adam Dunkels /
Swedish Institute of Computer Science); the GENET/PHY driver
(`src/kernel/genet.c`) is based on U-Boot's `bcmgenet.c` (GPL-2.0+, Amit Singh
Tomar) and Linux's GENET and Broadcom PHY drivers (GPL-2.0, Broadcom).
`src/lib/http`, `clock`, `tar` are MIT. Details: `NETWORK.md`.

## Build

```sh
./build.sh          # multicore release -> kernel8.img (Quake included)
USE_SMP=0 ./build.sh # explicit single-core diagnostic fallback
DEV=1 ./build.sh    # dev build: boot watchdog safety net, debug log held 20 s
```

Uses the **Zig** toolchain if present (`ZIG=/path/to/zig`, default
`~/tools/zig/zig`), otherwise a system LLVM (clang + ld.lld + llvm-objcopy).

Boot files: `kernel8.img`, `boot/config.txt`, `start4.elf`, `fixup4.dat` **and
`bcm2711-rpi-400.dtb`** (plus `bcm2711-rpi-4-b.dtb`) - without a DTB current
firmware never starts the ARM (black screen).

Debugging: a small on-screen log (`DEBUG_OVERLAY` in `src/kernel/dbg.h`)
shows boot stages, USB enumeration, key reports and fps. Ctrl+Alt+Del on any
USB keyboard (built-in or the KVM's virtual one) reboots via the watchdog.

## See it without a Pi

```sh
./test/render_test   # (built by the Makefile-free command below)
```

`test/render_test.c` compiles the *real* `draw.c`/`logo.c`/`sine.c`/`font.c` for
the host and dumps frames to `build/frame_*.ppm` (converted to `.png`). That's
how the logo art is verified on a dev box:

```sh
~/tools/zig/zig cc -O2 test/render_test.c \
    src/kernel/draw.c src/kernel/logo.c src/kernel/sine.c src/font/font.c \
    -o build/render_test && ./build/render_test
```

## Flash to the Pi

```sh
./flash.sh            # -> sd.img (loopback FAT32) to dd onto a microSD
./flash.sh /dev/sdb1  # -> write straight to a FAT32 partition
```

The boot partition needs: `kernel8.img`, `boot/config.txt`, and the firmware
blobs `bootcode.bin`, `start4.elf`, `fixup4.dat` (fetched automatically).

## Layout

```
src/boot/boot.S      entry: core-0 check, stack, BSS clear, bl main
src/kernel/io.*      MMIO read/write, PERIPHERAL_BASE
src/kernel/mb.*      VideoCore mailbox (framebuffer allocation)
src/kernel/fb.*      1920x1080 32bpp BGR framebuffer, cached back buffers
src/kernel/hvs.*     our own HVS display list (planes, scaling, flip)
src/kernel/blit.c    bitmap blits for the generated assets
src/kernel/draw.*    pixel/rect/circle/ring/char primitives
src/kernel/logo.*    the animated logo (spinner + wordmark + bar)
src/kernel/sine.*    256-entry sine table (integer trig)
src/kernel/kernel.*  main loop: timer -> logo/dash render, keyboard poll
src/kernel/mmu.*     identity MMU + caches (RAM WB, VC/DMA memory NC, MMIO dev)
src/kernel/usbhid.*  PCIe -> VL805 xHCI -> hubs -> HID boot keyboards (polled)
src/kernel/kbd.*     logical keys from USB HID (+ serial)
src/kernel/dbg.*     on-screen debug log
src/font/font.*      8x8 VGA font (224 glyphs)
boot/config.txt      Pi boot config (arm_64bit, no splash, 1080p)
link.ld              load at 0x80000, .text.boot first, 32 KB stack
```

## How the animation works

`kernel.c` reads the generic timer (`cntpct_el0`/`cntfrq_el0`, readable at EL2)
and converts to elapsed **ms**. Because the spinner head and the bar fill are
derived from wall-clock time (not a frame counter), the animation stays at the
right speed even though the render loop is busy. The logo loops every 4 s; the
bar fills over 2.2 s.
