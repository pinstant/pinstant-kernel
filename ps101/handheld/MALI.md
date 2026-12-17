# PS101 PGL backend

PGL retains the SDK front end and the same clipped geometry as the ARM
reference rasterizer. The game module calls the kernel through version 2
of the PS101 service table. Dashboard quads still use the R40 Pocket path.
The MT6592 backend uses one geometry processor for polygon lists and
one pixel processor for tiled rendering. The CPU transforms, clips and
culls vertices, builds commands and expands the final RGBA image to
640 × 480 RGB565. No Linux runtime, external GPU firmware or clock
overrides are involved.

## Memory and lifetime

| Physical address | Use |
| --- | --- |
| 0x82ff0000 | GPU page directory and four page tables |
| 0x83000000–0x83ffffff | 16 MiB uncached GPU arena mapped at GPU VA 0x01000000 |
| 0x83000000–0x8303ffff | PP streams, shader programs, polygon lists |
| 0x83040000–0x830fffff | GP commands |
| 0x83100000–0x831fffff | PLBU heap |
| 0x83200000 | 320 × 240 RGBA output |
| 0x83300000–0x834fffff | Up to 10,000 clipped triangles |
| 0x83500000–0x83ffffff | Persistent textures from below, transient copies from above |

Texture IDs match PGL. An update during a frame preserves the version
already referenced by earlier triangles. Temporary allocations expire
after PP completion. The cache is reclaimed between frames. The driver
checks MFG power, clock and core IDs, bounds submissions, resets the
processors and gates the power island on exit. A rejected job drops that
frame and switches the remaining session to CPU rendering. The backend
targets Quake's 320 × 240 frame sequence. It assumes a new depth buffer
per frame and supports nearest sampling at level zero. It approximates
varying colour with a triangle average. Blended textured materials use
the sampled RGBA directly. Mid-frame clears and general GL state are
incomplete.

## Reproduce the hardware check

Run in kernel/ps101 with U01 waiting on the connected device.

```powershell
wsl.exe -d Ubuntu --exec bash handheld/probe.sh -DUTGARD -DMFG_TEST
if ($LASTEXITCODE -eq 0) { python send.py out/profile.pin --run }
```

The three PASS lines cover an asymmetric colour clear, a full texture
copy and a textured triangle. The triangle excludes exact edge ties.
The monitor should report MFG END 00001F12 and RETURN.

In a RAM dashboard session, four-byte USB commands include `G` with a
binary 0 or 1 followed by two zero bytes to force CPU or allow GPU for
the next launch. A question mark padded with three zeros reports frame,
GPU and player counters. `U01!` at Home returns to the calling monitor
and discards the session. Close any keyboard bridge before using a
second serial client.

## References and licence

The register map follows the [Lima register definitions](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/lima/lima_regs.h).
The PP clear and reload programs and render state are based on Mesa
23.3.0 [Lima](https://gitlab.freedesktop.org/mesa/mesa/-/tree/mesa-23.3.0/src/gallium/drivers/lima),
especially lima_screen.c, lima_blit.c, lima_job.c, lima_texture.h and
lima_gpu.h. The following notice applies to that material.

```
Copyright (c) 2017-2019 Lima Project

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sub license,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the
next paragraph) shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```
