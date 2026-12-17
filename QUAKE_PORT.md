> **Retired (OS 7.2, 2026-12-13).** The built-in port described here
> (`src/quake`, `src/kernel/quake_glue.c`, Q on the dashboard) was removed
> from the kernel. Quake is the packaged `com.idsoftware.quake`. This file is
> history; the sources are in git before the retirement commit.

# Quake on the Pi 400 (bare metal, V3D-accelerated GLQuake)

Goal: id Software's Quake 1 (GLQuake renderer, GPL-2.0) running on our own
kernel, drawn by the V3D 4.2 GPU through "pgl" (a small GL 1.1 subset),
playable with the keyboard. No Linux anywhere on the Pi.

## Status

| # | Milestone | Status |
|---|-----------|--------|
| 1 | Runtime: freestanding libc (malloc, string, stdio + RAM files, scanf subset, math, qsort, setjmp) | done - `src/libc`, host-tested (`test/libc`) |
| 2 | Data: shareware `pak0.pak` loaded by the firmware (`initramfs pak0.pak 0x10000000`) into a RAM file system | done, verified on the Pi |
| 3 | Quake runs: Host_Init, console, game loop, timer, keys, demo1 plays | done on the Pi with the **software** reference rasteriser (`PGL_SOFT=1`), 640x360 HVS-scaled |
| 4 | pgl on V3D: GLQuake drawn by the GPU | done: world, lightmaps, alias models, particles, sky, water, 2D; 1280x720 HVS-scaled, 60 fps (vsync), GPU ~4 ms/frame |
| 5 | Playable: controls, menus | done: menu -> New Game -> start map, move/turn/fire/jump verified on the Pi |

Screenshots: `docs/quake/`.

## Layout

```
src/libc/        freestanding C library (our code, GPL-2.0)
src/pgl/         pgl: GL front-end (pgl.c), back-ends pgl_v3d.c (GPU) and
                 pgl_soft.c (reference software rasteriser), GL/gl.h
src/quake/       id's Quake source (WinQuake/GLQuake files, GPL-2.0, headers
                 intact) + our platform files: sys_pi.c, gl_vidpi.c, in_pi.c,
                 pi_platform.h; QUAKE_SOURCES lists what is built
src/kernel/quake_glue.c   platform layer: heap, pak, time, keys, display
src/kernel/pgl_shaders.h  QPU shader variants generated from Mesa (tools/v3d-ref/pgl)
data/quake/id1/pak0.pak   shareware data (see below)
test/libc/       host test of the libc (WSL: bash run.sh)
test/quake_host/ host build of Quake + pgl soft back-end (WSL), dumps PPM frames
```

## Build and run

```sh
EXTRA_CFLAGS="-DBOOT_WATCHDOG" ./build.sh            # V3D back-end (default)
PGL_SOFT=1 EXTRA_CFLAGS="-DBOOT_WATCHDOG -DQUAKE_RENDER_W=640 -DQUAKE_RENDER_H=360" ./build.sh
QUAKE=0 ./build.sh                                   # kernel without Quake
```
Netboot: push `kernel8.img`, `pak0.pak` and `boot/config.txt` (has the
`initramfs pak0.pak 0x10000000` line) to the TFTP dir. On the dashboard press
**Q** to start Quake (`-DQUAKE_AUTOSTART=1` starts it at boot). Extra Quake
arguments: `-DQUAKE_CMDLINE='"+map e1m1"'`.

Host test (WSL Ubuntu; copy the tree to a local disk first):
`bash test/quake_host/build.sh && /tmp/hq/host_quake pak0.pak /tmp/hq/out 200 50`.

## Memory map

| Range | Use |
|---|---|
| 0x80000 .. | kernel image (+ Quake, libc, pgl), then NOLOAD bss, 1 MB stack, .dma, .fbmem, .gpumem |
| 0x10000000 | pak0.pak (firmware initramfs), 18 MB; link.ld asserts the kernel ends below it |
| 0x40000000 .. 0x80000000 | libc heap (1 GB, cached); Quake's hunk (96 MB) is malloc'd from it |

## Data

`data/quake/id1/pak0.pak`: Quake shareware 1.06, 18,689,235 bytes, md5
`5906e5998fc3d896ddaf5e6a62e03abb` (matches the known shareware 1.06 hash),
from archive.org item `quake-shareware-pak`. The shareware episode is freely
redistributable by id Software's shareware licence; treated as data only.

## Decisions / notes

- 64-bit: Quake's progs code stores pointer differences in 32-bit ints
  (string offsets relative to `pr_strings`). Fine here because the kernel image
  and the heap are within 2 GB of each other.
- Quake source edits are minimal and marked `pi400:` (console.c Con_DebugLog).
- `gl_ztrick` defaults to 0 (we clear depth every frame; a tile-based GPU
  clears for free).
- 15 s boot watchdog is fed from the Quake frame loop and from console output.

## Controls

id's `default.cfg` (arrows move/turn, Ctrl fire, Space jump, Enter/Esc menus,
`~` console) plus `id1/autoexec.cfg` built into the kernel: W/A/S/D move and
strafe, E jumps. Quit (menu -> Quit) reboots straight to the dashboard.

## pgl V3D back-end (src/pgl/pgl_v3d.c)

- One bin+render job per frame. Each pgl batch -> GL_SHADER_STATE (fresh
  record + uniform streams), CFG_BITS, BLEND_CFG, COLOR_WRITE_MASKS,
  VERTEX_ARRAY_PRIMS. Viewport packets only when the viewport changes.
- Shaders: three variants (TEX, TEX_ATEST, COLOR) compiled by Mesa offline
  (tools/v3d-ref/pgl -> src/kernel/pgl_shaders.h).
- The front-end (`pgl.c`) transforms on the CPU; with `pgl_clip_vk = 1` it
  emits Vulkan clip space (y down, z in [0,w]) to match the Mesa shaders.
- Winding: `clockwise_primitives = 1` makes GL-front faces "forward" after the
  y flip (found on hardware: 0 culled the world and drew models inside-out).
- Textures: RGBA8, full mip chain in Mesa's slice layout and tilings, texture
  + sampler state and FS uniforms stored after the chain in the same BO.
- Render target: 1280x720 RGBA8, stored raster with R/B swap (= XRGB) into
  one of two output BOs; the HVS scales it to 1920x1080.
- GPU pool 200 MB (`V3D_POOL_MB`), binner overflow handed out in 512 KB chunks
  (8 MB). Every submit has a 2 s timeout; failures are logged, never hang.
- Stats line at the top (`-DQUAKE_HUD=0` hides it): fps, GPU job time, CPU
  build time, draws, vertex/record bytes, textures, pool use.

## Bugs found on the way

- `pak_size()` took dirofs+dirlen as the pak size, but id's pak0.pak stores
  `progs.dat` *after* the directory: demos played, New Game failed with
  "progs.dat has wrong version number (0 should be 6)". Now the max of all
  entry ends.
- Sbar is only redrawn for `vid.numpages` frames in GLQuake (it relied on the
  front buffer keeping it); patched (`pi400:` in sbar.c) to draw every frame.

## Texture leak (fixed)

Symptom (user report): after some minutes of demos/play the world drew
untextured and the menu showed white blocks; HUD `tex 4031 pool 176/200M`.

Cause: id's `GL_LoadTexture` (gl_draw.c) only put *unnamed* textures in its
cache table (`numgltextures++` sat in the `else` branch), so every named
texture - map textures, model skins, sprites - was uploaded again under a new
texture number on every map load. Texture numbers passed pgl's 4096-name
table (-> drawn untextured/white, uncounted) and the GPU pool filled up.

Fix:
- gl_draw.c (`pi400:`): named textures are cached; same name with other
  pixels or size (another map's texture) is re-uploaded under the same number
  (FNV-1a checksum of the 8-bit data). MAX_GLTEXTURES 1024 -> 2048.
- v3d.c: real BO freeing (`v3d_bo_free`): first-fit free list with
  coalescing, the top range returns to the bump pointer.
- pgl_v3d.c: re-specifying a texture with the same size reuses its BO; a new
  size or `glDeleteTextures` retires the old BO, freed only after the next
  frame's GPU job has completed (submit is synchronous, so that is the fence;
  kept longer if a job failed).
- pgl.c: `glDeleteTextures` implemented; texture names up to 16384; names out
  of range and pool exhaustion are counted in the HUD's `fail` (pool
  exhaustion also logs once).
- Per-frame buffers (vertices 6 MB, records 3 MB, control lists) are reset
  every frame, so nothing else grows.

Verified on the Pi: demos cycling 11 minutes - `tex` stayed at 243 and pool at
70/200 MB from minute 2 on; then New Game and `map` through start, e1m1-e1m6
and back to e1m1 - `tex` 415, pool 78/200 MB, flat on revisits, `fail 0`,
textures and menu correct (docs/quake/texleak_*.jpg).

## Known issues / next

- Frame submit is synchronous (CPU waits ~4 ms for the GPU); async would free
  that time but 60 fps is already reached.
- A glClear after draws in the same frame is ignored (GLQuake doesn't do it).
- Lightmap updates mid-frame apply to the whole frame (GPU reads at frame end).
- Sound: out of scope. Early-Z off (not needed for 60 fps).
