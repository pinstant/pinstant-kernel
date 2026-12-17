The current interactive build and recovery instructions are in [Pinstant Pocket](pocket/README.md). The following notes describe the earlier boot experiment.

# Pinstant on R40 • First native boot

This ARMv7 target uses the GA36-MB A33 Gecko card's existing Boot0 and U-Boot to initialise DRAM and the display. It runs without a Linux kernel, libc, SDL or firmware services during its own execution. It links Pinstant's original draw.c, logo.c and font2.c. The ARM64 scheduler, SDK loader, Mali rendering, storage drivers and interactive dashboard still need ports.

## Test image

The known Android boot container at 84 MiB has a 2048-byte header and a kernel load address of 0x40008000. The test image replaces its first ARM NOP with a branch to 0x40608000, appends the native code after the original compressed kernel and device tree, and updates the length and SHA-1. Pinstant uses its own stack and a 640 × 480 XRGB surface at 0x44000000. It selects a compatible active full-screen display layer and temporarily repoints it. The screen reads active-low PE4–13. Press Start after half a second or wait about ten seconds to resume the goodluckOS kernel at its second NOP. If no supported layer is active it skips the screen. The serial gadget is a Linux service, so it is unavailable during this test.

The separate standalone.boot has no Linux payload or timeout. It is a development artifact and the card installer does not select it. A standalone image needs a working display path and power controls before it is appropriate for normal boot.

## Build and test from the R40 workspace

    bash kernel/r40/build.sh
    python3 kernel/r40/package.py
    PYTHONPATH=.tool python3 kernel/r40/emulate.py

Zig 0.13, Unicorn, pyelftools and Pillow are in .tool. The emulator executes the actual machine code, simulates the timer and register values, checks the Start and timeout paths across counter wrap, verifies the handoff registers and display restoration, and saves previews. It does not emulate real U-Boot loading, DSI, physical GPIO or Linux startup.

## Recovery

With the 8 GB card in the Mac reader, open native/restore-goodluck.command. It checks the exact test image and restores the changed bytes from the original goodluckOS image. The installer pins the tested digests, so retain the matching test.boot and restore.boot files. Rebuild into a separate output directory before changing the test version. No filesystem partitions are rewritten.

## Board references

The button map was checked against the device tree appended to the actual goodluckOS kernel. Upstream references include [goodluckOS GA36-MB](https://github.com/CodeZombie/goodluckOS/blob/main/kernel/dts/ga36mb.dtsi), [Linux sun4i display backend](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/sun4i/sun4i_backend.h) and [A33 clock gates](https://github.com/torvalds/linux/blob/master/drivers/clk/sunxi-ng/ccu-sun8i-a23.c).

## Confirmed hardware baseline • 15 December 2026

The owner reported the native screen and controls working on the 8 GB card. After handoff the Mac detected GA36MB, goodluckOS 7.2.9-dirty reported a fresh boot, Puppy was running and the USB controller was configured. The boot region read through Linux matched SHA-256 1a7ef008e8c605d80a4adac6b2817fefdf16139e5dc16ca29ece45f4ed628f0f. The in-place test variant is the hardware-confirmed build. The standalone payload has only been emulated.

The first-boot subdirectory under native preserves this pair of boot regions and the matching restore command independently of later builds. The 8 GB card was not fully backed up. The original stock R40 backup is separate.
