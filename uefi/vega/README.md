# PC64 Vega bring-up, 17 December 2026

The paired Ryzen 5 3500U reports PCI 1002:15d8 rev c2 and a 1920×1080
XRGB framebuffer with pitch 1920. It runs the normal PC64 executable.
No evidence from this test establishes Radeon 890M support.

## Measured on the device

With a signed cart build, run `pinctl cart --pc launch org.pinstant.prism`,
wait a few seconds, then `pinctl cart --pc gpu` and `pinctl cart --pc home`.
The paired commands expose fixed diagnostics. They do not accept addresses.
The EFI PCI I/O resource index differed from the PCI configuration BAR
number. The probe matches the BAR5 base against the resource descriptors
and reads only a bounded set of status registers on this PCI revision.

* UMA 3072 MiB. GFXOFF status 2 (on). GRBM 00003028, GB 24000011.
* CP halt mask 0x15, MEC halt mask 5, RB0 unset. SDMA0 halted, ring disabled.
  No firmware-provided graphics queue is available. The probe never
  writes registers. PGL remains on the CPU.
* Prism v2 averaged 3179 µs for presentation versus 13980 µs for a full
  firmware blit. Snake Pocket v3 at its static title measured 31 µs versus
  13989 µs. These measurements include scaling and exclude rendering,
  input and the frame limiter. The first frame warms up the path. The
  next 16 compare eight full frames each. Later readings use an exponential
  moving average with weight 1/8.
* The display path tracks changed horizontal spans on 320×240 frames,
  expands to aligned groups of four pixels, and issues streaming stores
  to the GOP framebuffer. Dense updates use the faster full-frame path.
  Unsupported layouts keep firmware blits. Test from the project root
  with `clang -O2 kernel/uefi/test_scanout.c -o /tmp/scan && /tmp/scan`.

## Offline test

The firmware hashes come from Ubuntu Jammy linux-firmware
20220329.git681281e4-0ubuntu3.42, package SHA-256
`ca7b1966610574959c044476f905761fb37a2cf2c0ea87778286a6f921afdcf1`.
Use extracted, uncompressed amdgpu files. No firmware is shipped in the
repository or loaded on the PC. The mobile RLC differs from the AM4 file.
Run with Clang and LLVM 14, including the AMDGPU backend.

```sh
python3 kernel/uefi/vega/prepare.py ~/ps101-build/vega/lib/firmware/amdgpu out/vega
```

This checks nine file digests and payload bounds, compiles a GFX902
compute kernel, checks the disassembly, and compares a native simulation
with an independent span reference. Retain triangle.o for AMDHSA metadata.
The raw .text alone lacks launch configuration. The test requires 1200
groups of 64 lanes and one pointer to an isolated 307200-byte GPU buffer.
Use `--readback FILE` to compare a complete scratch result after dispatch.

## Work still needed

The EFI runtime lacks a GPU memory allocator, address translation setup,
firmware loading, queue initialization, submission and fence handling.
First establish scratch memory disjoint from firmware scanout, then verify
a bounded queue completion and readback before routing PGL draws to Vega.
The offline test does not establish GPU execution. Retain the software
path and the previous bootable USB slot throughout hardware bring-up.
