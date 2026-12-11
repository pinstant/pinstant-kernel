# GPU Plan: fast games on a bare-metal Pi 400

> **Ground rule (user decision, 2026-12-05): no Linux, ever.** This is a bare-metal
> project, and the ambition is the point. The "minimal Linux + Mesa" route was looked at
> and **ruled out by choice**. Every option below runs on our own kernel.

## Decisions (user, 2026-12-05)

- **What it is:** an interesting games console with its own SDK. Targets are **all three**:
  emulators, ports of existing games, and brand-new games written for the SDK.
- **3D API:** our own 3D API is fine, but don't reinvent the wheel. Vulkan (Mesa v3dv)
  makes ports easier, so it stays the goal (M7) unless it turns out to cost much more than
  the custom path. The SDK's own 3D API can sit on top.
- **Licence:** the project is **GPL** (GPL-2.0, so Linux driver code such as vc4/v3d
  can be used directly, not just read).
- **Build machine:** the dev PC may build whatever is needed (Mesa shader compiler,
  precompiled shaders, cross toolchains). Nothing Linux runs on the Pi.

**TL;DR.** Do it in two layers and don't skip the first one:

1. **Use the 2D hardware first: HVS planes, cached back buffers and 4 cores.** This takes
   weeks, not months. Afterwards the dashboard, Doom, 2D games and CPU emulators (NES to
   PS1) all run at 60 fps, scaled to 1080p for free. The HVS is also the display path
   that any V3D output will go through anyway.
2. **Bring up V3D 4.2 ourselves, built as a "mini DRM v3d kernel"** (buffer objects,
   GPU MMU, job submit, wait). Drive it first with our own command lists and precompiled
   shaders (triangle, cube, a GPU-drawn dashboard). Then put **Mesa's v3dv (Vulkan) and
   v3d (GLES 3.1) on top of it through an ioctl shim**. That gives real Vulkan and GL
   with no Linux, and the half we write first is the half Mesa needs.

The first spike is **"HVS takeover"**: our own display list with two planes, one
scaled, flipped by a single register write. It takes 2 to 4 days. The second spike runs
in parallel: **"V3D wakes up"** (power it on, read the ident registers, run one job).

---

## 0. Corrections to RESEARCH.md (noted here, RESEARCH.md left untouched)

| RESEARCH.md says | Correct |
|---|---|
| Mesa's open V3D driver is "**lima**" | lima is the **Mali-400** driver. The Pi 4 drivers are Mesa **`v3d`** (GLES 3.1 / GL 2.1, Gallium) and **`v3dv`** (Vulkan), both in `src/broadcom/` ([Mesa v3d docs](https://docs.mesa3d.org/drivers/v3d.html)). |
| GPU is "VideoCore **VII**" | BCM2711 has **VideoCore VI** with a **V3D 4.2** 3D core: 2 slices × 4 QPUs = 8 QPUs at about 500 MHz ([py-videocore6](https://github.com/Idein/py-videocore6)). VII / V3D 7.1 is the Pi 5. |
| "Cortex-A72 @ 1.5 GHz" | The Pi 400 ships at **1.8 GHz**. |
| GLES via the closed `start.elf` path | Not on the Pi 4. The firmware has no 3D API there. V3D is driven from the ARM only, which is why Circle/Ultibo-style firmware GL does not exist on the Pi 4 ([Circle docs](https://circle-rpi.readthedocs.io/en/latest/subsystems/vc4.html)). |

## 1. What "games" means (this decision drives everything)

| Target class | Examples | Where the time goes | GPU path needed |
|---|---|---|---|
| **a1. Native 2D / software-3D ports** | Doom (`src/doom`), Quake 1 software, homebrew sprite games, the dashboard itself | CPU drawing and memory bandwidth | **A**: HVS scaling and planes, cached buffers, multicore. No V3D needed. |
| **a2. Native hardware-3D ports** | Quake 2/3 (GL), homebrew 3D, a fancy 3D dashboard | Triangles and fill | **B1** (our own API, needs code changes in each game) or **B2** (real GL ES / Vulkan) |
| **b1. CPU emulators** | NES, SNES, GB/GBA, Genesis, PCE, Amiga, PS1 (software GPU) | CPU emulation. The GPU only does the final scale and filter. | **A**. The HVS polyphase scaler does the integer or smooth upscale for free. Emu68 does exactly this on the Pi 4 (see §2A). |
| **b2. GPU emulators** | N64 (GLideN64/Rice), PSP (PPSSPP), Dreamcast (Flycast), PS1 enhanced | Shaders, render-to-texture, many draws | **B2** (GLES 3.x / Vulkan). B1 is not enough unless the renderer is rewritten. Expect "some games playable", even on Linux. |
| **c. Existing Linux/SDL/GL ES games** | Anything using SDL2 + GLES | Same as a2/b2, plus an SDL backend | **B2**, plus a small SDL2 video/input/audio backend for our OS |

**Questions for the user:**

1. **Which classes matter most, in order?** (a1 + b1 are reachable in weeks; a2 with
   our own API in months; b2 + c need the Mesa port.)
2. **Is "our own GPU API" a fine end state, or is "real Vulkan/GLES on bare metal" a
   goal in itself?** In other words: stop at B1, or carry on to B2?
3. **Licence:** is the project open source, and is it GPL-2.0-compatible? Linux's
   `vc4`/`v3d` drivers are GPL-2.0. Mesa is MIT, so it is fine either way. If we stay
   non-GPL, we read the Linux drivers for register facts but do not copy code.
4. **Build host:** may a dev PC (Windows, or WSL on it) run Mesa's shader compiler at
   *build time* to precompile shaders for B1? Nothing Linux runs on the Pi.

## 2. Options (bare-metal only)

### A. 2D done properly: HVS compositor + cached buffers + 4 cores + DMA

**What it is.** We stop pushing whole frames through the mailbox and drive the **HVS**
(Hardware Video Scaler) ourselves. The HVS reads a *display list* in its own dlist SRAM.
Each entry is a plane: format, position, size, alpha, an optional polyphase scaler and
a palette. The HVS composites all the planes on the fly every scanline, so no blit
happens.

- **This has been done bare-metal on the Pi 4.** Emu68's `VideoCore.card`
  ([github.com/michalsc/VideoCore.card](https://github.com/michalsc/VideoCore.card),
  `src/vc6.c`) writes its own BCM2711 ("VC6") dlist at HVS base + 0x4000 (bus
  `0x7e404000`, ARM `0xfe404000`) and switches to it by writing `SCALER_DISPLIST1`
  (HVS + 0x24). It builds a scaled main plane plus a palettised **hardware mouse-sprite
  plane**, and has selectable scaling kernels (Mitchell-Netravali B/C, integer, unity).
  It uses no V3D at all. The firmware's own HDMI setup (pixel valve, HDMI) stays as it
  is, and we only replace the plane list. (No licence file was found in that repo:
  treat it as a reference only.)
- Register and format reference: Linux `drivers/gpu/drm/vc4/vc4_hvs.c`, `vc4_plane.c`
  and `vc4_regs.h` (the HVS5 / BCM2711 paths) ([kernel docs](https://docs.kernel.org/gpu/vc4.html)),
  plus the dlist format notes in [cleverca22's gist](https://gist.github.com/cleverca22/b602c32228ac9c0a051c37513cdddb50).
- **Page flipping becomes one register write at vblank** (`SCALER_DISPLIST1` = the new
  list) instead of the mailbox `SET_VIRTOFF` + `WAIT_FOR_VSYNC` round trip we do today.

**The CPU-side win is probably the biggest single fps gain.** `mmu.c` maps the VC
framebuffer as **Normal non-cacheable**, and `draw.c` renders straight into it. Every
read-modify-write (alpha, anti-aliased circles, fonts) therefore goes to DRAM uncached.
Instead:

- Render into **cacheable ARM-RAM back buffers**, `dc cvac` (clean to the point of
  coherency) the dirty lines, and point the HVS plane at that buffer. No copy is needed:
  the HVS can scan any bus-addressable RAM (Emu68 does this).
- **Split the screen into bands for cores 1–3** (spin-table wake-up, which we don't have
  yet), and use NEON for fills, blends and blits.
- **Redraw only what changed**, and move static layers (background, tiles) to their own
  HVS planes so they are never redrawn.
- The **DMA engine** (2D stride mode, plus the DMA4 40-bit channels on 2711) can do bulk
  copies and clears in the background. It is a nice-to-have, because 4 × A72 with NEON
  will usually beat it.

| | |
|---|---|
| Performance ceiling | 1080p60 for the dashboard and any 2D or software-rendered game. Low-res games are scaled to fullscreen at **zero CPU cost**. No 3D. |
| Effort | HVS planes + flip: **1–2 wk**. Cached buffers: **0.5 wk**. SMP + banded renderer + NEON: **2–3 wk**. DMA: **1 wk** (optional). **Total about 5–7 wk.** |
| Risk | **Low.** The design has been proven bare-metal (Emu68) and the registers are documented in Linux source. The main risk is a firmware/HVS interaction (for example the firmware rewriting dlist memory), and spike A tests exactly that. |
| What runs at the end | Dashboard at 60 fps, Doom fullscreen, Quake 1 (software), 2D homebrew, all CPU emulator cores, plus hardware cursor/overlay planes. |
| Boot time | Unchanged (about the same as today). |
| Licensing | Our own code. Linux vc4 is a GPL-2.0 reference only. |

### B1. Our own V3D 4.2 driver + a small custom 3D API

**What it is.** The Pi has no public V3D 4.2 spec: Broadcom documentation is NDA-only
([Mesa docs](https://docs.mesa3d.org/drivers/v3d.html)). There is still enough open
source to do this:

- **Kernel side:** Linux `drivers/gpu/drm/v3d/` (about 6k lines, GPL-2.0) shows power
  and reset, the **V3D MMU** page tables, the bin/render job queues, TFU (texture
  formatting unit), CSD (compute dispatch), interrupts and the overflow-memory handling
  for the binner.
- **Command lists:** Mesa `src/broadcom/cle/v3d_packet.xml` (MIT) is a machine-readable
  definition of **every control-list packet for V3D 4.x**. We can generate C packing
  code from it, exactly as Mesa does.
- **Shaders:** the QPU ISA is understood. Mesa's `src/broadcom/compiler` + `qpu/` is the
  compiler and disassembler, and [py-videocore6](https://github.com/Idein/py-videocore6)
  is a hand assembler for V3D 4.2 QPUs. For B1 we **precompile a fixed set of shaders
  offline** (Mesa's compiler on the dev PC, or hand-written QPU code) and load the
  binaries.
- Power and clock come from firmware **mailbox tags** (set domain state for V3D, set
  clock rate for the V3D clock id), the same way Linux's `raspberrypi-power` and
  `clk-raspberrypi` drivers do it. V3D registers are at `0xfec00000` (hub) / `0xfec04000`
  (core 0).
- **Prior bare-metal work is thin.** The Circle docs say 3D is not available on the
  Pi 4. EPITA LSE 2022 has a talk on a Pi 4 GPU driver (slides unavailable). Expect to
  be among the first to publish a bare-metal V3D 4.2 triangle. That is a feature, but
  it is also why this is the riskiest part.

| | |
|---|---|
| Performance ceiling | Close to the hardware for what the API exposes (see §4). We control everything: no driver overhead and no compositor. |
| Effort | Power/MMU/ident/first job: **2–3 wk**. First triangle: **+3–6 wk** (the debugging is blind: hangs, binner overflow, tile state). Textures, depth, a small "pgl" API: **+4–6 wk**. **About 3–4 months** to a spinning textured scene and a GPU-drawn dashboard. |
| Risk | **Medium-high.** There is no spec, and GPU hangs are opaque. This is mitigated by mirroring Mesa's exact packet sequences, since Mesa's CLs are known-good. |
| What runs at the end | Our own 3D demos, a GPU-composited dashboard, and *ported* games rewritten for our API. Not stock GL games. |
| Boot time | Unchanged. Shaders are precompiled, so there is no runtime compiler. |
| Licensing | Our code. Mesa is MIT (fine to vendor). Linux v3d is a GPL-2.0 reference. |

### B2. Mesa v3dv (Vulkan 1.3) + v3d (GLES 3.1) on a bare-metal "DRM v3d" shim

**What it is.** Mesa's userspace drivers talk to the kernel only through a small,
stable **v3d DRM uAPI**: `GET_PARAM`, `CREATE_BO`, `MMAP_BO`, `GET_BO_OFFSET`,
`SUBMIT_CL`, `SUBMIT_TFU`, `SUBMIT_CSD`, `WAIT_BO`, plus syncobjs (and `SUBMIT_CPU` in
newer Mesa). If we implement those calls in-process on top of B1's kernel half, Mesa
does not know it isn't on Linux. This approach has precedent:

- Mesa already ships **drm-shim** (`src/drm-shim`, with a **v3d backend** in
  `src/broadcom/drm-shim`), which intercepts exactly these ioctls so the driver can run
  without hardware ([drm-shim docs](https://docs.mesa3d.org/ci/drm-shim.html)). Mesa
  also has the historical `v3d_simulator.c` wrapper. Our shim is "drm-shim with a real
  GPU behind it".
- Haiku got Mesa's RADV running on its own (non-Linux) kernel through a libdrm/ioctl
  compatibility layer ([OSNews](https://www.osnews.com/story/134103/early-progress-made-on-porting-radeon-vulkan-driver-to-haiku/)).
- Driver status: v3d is **GLES 3.1 conformant** on the Pi 4
  ([Igalia, 2020](https://blogs.igalia.com/itoral/2020/01)), and v3dv is Vulkan **1.0
  conformant** (Nov 2020) and **1.2 conformant** (Aug 2022), and **exposes 1.3** since
  Mesa 24.3 ([Phoronix](https://www.phoronix.com/news/Mesa-24.3-V3DV-Vulkan-1.3)).

**What we'd need underneath:**

- a libc (picolibc or newlib)
- `malloc`
- **threads**: Mesa uses `util_queue` and `thrd_*`/`mtx_*`/`cnd_*`, so we need a small
  SMP scheduler plus futex-like waits
- `mmap`-ish BO mapping (identity map, so trivial)
- `getenv`/`clock_gettime` stubs
- no dynamic loading (link statically)
- for the **GLES** path, a **C++ runtime**, because Mesa's GLSL front end is C++

**v3dv + NIR + SPIR-V is plain C11**, so **Vulkan is the cheaper port**. GL can then
come from **Zink** (GL over Vulkan) or from v3d Gallium directly. On top we add a WSI
that presents to an HVS plane (our own `VK_KHR_display`-style surface).

| | |
|---|---|
| Performance ceiling | The same as Linux Mesa on the Pi 4 (§4), and slightly better in practice: no compositor and no context switches. |
| Effort | libc + threads + SMP scheduler: **4–6 wk**. Shim/kernel half beyond B1 (syncobjs, the job scheduler, the CSD/TFU queues, BO caching): **4–6 wk**. Mesa build port (Meson cross-build, stubbing `os_*`, static link): **4–8 wk**. WSI to HVS: **1–2 wk**. **About 4–6 months after B1**, or about **7–10 months total**. |
| Risk | **Medium.** The driver itself is conformance-tested, so the risk is in our plumbing (threads, memory ordering, cache maintenance). It is much easier to debug than B1, because Mesa's `V3D_DEBUG=cl,qpu` dumps tell us what the GPU was told. |
| What runs at the end | `vkcube`, then real Vulkan/GLES 3.1 apps: ioquake3 (GLES), GLES/Vulkan-based emulator renderers (GLideN64, PPSSPP, Flycast), and SDL2 games with a small SDL backend. |
| Boot time | Driver init in milliseconds. Shader compiles at first use can stutter, so ship a Mesa disk shader cache on the SD. The binary is **+10–20 MB**. |
| Licensing | Mesa is MIT, so it is fine for any project licence. |

### Other things checked (not recommended)

- **Circle / Ultibo:** their accelerated GL is the old VC4 firmware path for Pi 1–3,
  32-bit only. It is not available on the Pi 4/5 ([Circle docs](https://circle-rpi.readthedocs.io/en/latest/subsystems/vc4.html)).
  Circle remains a good *reference* for SMP, USB and EMMC2, but not for the GPU.
- **An RTOS with a GPU driver** (FreeRTOS, Zephyr): none ship V3D support. They would
  only replace the threads part of B2, which we can write ourselves in a few weeks.
- **GPGPU-only use of V3D** (CSD compute, py-videocore6-style): about 32 GFLOPS peak.
  Interesting for software rasterisers or emulator assists, but not a renderer on its own.
- **Minimal Linux + Mesa:** ruled out by choice (no Linux, ever).

## 3. Recommendation and roadmap

**Do A now, then B1 built as the bottom half of B2, then B2.** A gives the user-visible
"FAST" in weeks and builds the display path that V3D output needs anyway. B1's kernel
half (power, MMU, BOs, submit, wait) is the same code the Mesa shim needs, so nothing is
thrown away. Writing it as the DRM-v3d interface from day one keeps that true. How far
to go into B2 is the user's call (question 2).

Every milestone is provable with the existing loop: netboot, KVM screenshot, fps in the
debug overlay.

| # | Milestone (what appears on screen) | Est. | Proves |
|---|---|---|---|
| **S-A** | **Spike, "HVS takeover":** our own dlist with **two planes**: the dashboard at 1080p, plus a 320×200 checkerboard scaled ×5 with 50 % alpha drifting over it. Flip by writing `SCALER_DISPLIST1` at vblank. | 2–4 d | Firmware lets us own the HVS; scaling, alpha and flip all work. |
| **S-B** | **Spike, "V3D wakes up"** (runs in parallel): power on via mailbox, print `V3D 4.2 · 2 slices · 8 QPU` from the ident registers, set up the V3D MMU, run one **TFU** or **CSD** job that fills a buffer we show as an HVS plane. | 1–2 wk | Clocks, power, MMU, job submit and completion, and GPU→HVS buffer sharing. |
| M1 | Dashboard rendered into **cached RAM**, presented by the HVS; fps counter at **60**. | 1 wk | The NC framebuffer was the bottleneck. |
| M2 | Cores 1–3 awake; banded renderer + NEON; a "stress" scene (100 alpha sprites) at 60. | 2–3 wk | SMP works and scales. |
| M3 | **Doom fullscreen**: 320×200 → 1080p via the HVS scaler, Mitchell vs integer toggle. | 1–2 wk | First real game, "free" scaling. |
| M4 | **First triangle** from V3D (binner + render CL from `v3d_packet.xml`, precompiled shaders). | 3–6 wk | The hard part of B1 is done. |
| M5 | Spinning **textured, depth-tested cube** at 1080p60; the `pgl` API v0. | 3–4 wk | Usable 3D. |
| M6 | **Dashboard tiles drawn by V3D** (scale/blur/shadows on the GPU), CPU near idle. | 2–3 wk | GPU paying off in our own UI. |
| M7 | libc + threads + the shim; **Mesa v3dv `vkcube` on bare metal**. | 3–4 mo | Real Vulkan with no Linux: the headline. |
| M8 | GL via Zink or v3d; **Quake 3 (ioquake3 GLES)** and one GPU-heavy emulator renderer. | 1–2 mo | "Existing games" class unlocked. |

## 4. Performance ceiling (either way)

| Fact | Number | Source |
|---|---|---|
| V3D 4.2 compute peak | 8 QPU × 4 lanes × 2 ops × 500 MHz = **32 GFLOPS** | [py-videocore6](https://github.com/Idein/py-videocore6), [CNX](https://www.cnx-software.com/2019/10/10/py-videocore6-raspberry-pi-4-gpgpu-python-library-videocore-6-gpu/) |
| API class | GLES **3.1** (conformant), Vulkan **1.2** (conformant), 1.3 exposed | Igalia, Phoronix (above) |
| Quake 3 on BCM2711 (CM4, Mesa) | **70–90 fps**, overclocked, dipping to 30–50 in heavy fights | [Jeff Geerling](https://jeffgeerling.com/node/3184) |
| Fill rate | Order of **1 Gpixel/s** (an estimate, not measured). 1080p60 = 124 Mpixel/s, so this leaves about 8× overdraw, less with blending or MSAA. | estimate, to be measured in M5 |
| CPU emulation | NES to PS1 run full speed on 4 × A72 under Linux RetroArch. N64/PSP/DC are partial, even on Linux. | community experience |

**Rules of thumb:** this is a mid-2000s-class GPU with a modern API. Quake 3 / PS2-lite
scenes are fine. For heavy 3D, **render at 720p and let the HVS upscale to 1080p for
free**, because fill rate, not geometry, is the wall. With option A alone the CPU is
the limit, and the A72s at 1.8 GHz are plenty for 2D at 1080p60 once we stop rendering
into uncached memory.

---

*Sources:* [Mesa v3d](https://docs.mesa3d.org/drivers/v3d.html) ·
[Mesa drm-shim](https://docs.mesa3d.org/ci/drm-shim.html) ·
[Linux vc4 docs](https://docs.kernel.org/gpu/vc4.html) ·
[HVS dlist gist](https://gist.github.com/cleverca22/b602c32228ac9c0a051c37513cdddb50) ·
[Emu68](https://github.com/michalsc/Emu68) / [VideoCore.card](https://github.com/michalsc/VideoCore.card) ·
[Circle VC4](https://circle-rpi.readthedocs.io/en/latest/subsystems/vc4.html) ·
[py-videocore6](https://github.com/Idein/py-videocore6) ·
[Igalia GLES 3.1](https://blogs.igalia.com/itoral/2020/01) ·
[v3dv 1.2](https://igalia.com/2022/08/01/Igalia's-Vulkan-driver-for-Raspberry-Pi-4-computers-achieves-1.2-conformance.html) ·
[v3dv 1.3](https://www.phoronix.com/news/Mesa-24.3-V3DV-Vulkan-1.3) ·
[Geerling Pi 4 gaming](https://jeffgeerling.com/node/3184) ·
[Haiku RADV port](https://www.osnews.com/story/134103/early-progress-made-on-porting-radeon-vulkan-driver-to-haiku/).
Effort figures are rough, for one focused developer, and should be re-estimated after
S-A and S-B.
