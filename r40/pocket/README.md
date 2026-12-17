# Pinstant Pocket on the R40

Interactive build installed on the 8 GB goodluckOS Panel 1 card, 15 December 2026. Target is the GA36-MB Gecko with an Allwinner A33, Cortex-A7 ARMv7 and a 640 × 480 LCD. This is a development port.

## First play

Power on with that card. At the Pinstant home screen, press and release one of these buttons within six seconds.

| Button | Action |
|---|---|
| A | Stay in the Pinstant dashboard |
| X | Play Starline immediately |
| Y | Start the SDK's native Snake |
| Start | Open the controller tester |
| B or no input | Continue into goodluckOS |

Holding B during early boot bypasses the dashboard. Once in the dashboard, use the D-pad and A to choose, B to go back, L1 or R1 to switch tabs, Start to focus the tabs, Y for details and **Select to continue into goodluckOS**. USB serial returns once Linux starts. Use the goodluckOS power menu for shutdown.

**L1 + R1 together** returns from any game or the tester. Fn also exits a game. The tester highlights the keys you press. If the physical legends differ, use Start at boot to see how the firmware reads them.

* **Starline** is a new test cartridge. Move left and right, hold A to boost and catch gold stars. Red rocks reset your score. In any NES game X pauses, L2 takes one snapshot and R2 restores it. The snapshot lasts until you leave the game.
* **Snake** lives under Games. Press A to start, steer with the D-pad and press Start to pause. High scores last until you leave the native environment.
* **Pulse** is a separately compiled timing game. Press A while the moving dot is inside the mint zone. Start pauses.
* **Retro** lists Starline and the cartridge library. The card reader can add uncompressed games to HOME while the unit is off. Use short filenames and eject the card before inserting it. The scanner lists up to 99 additional titles and examines at most 1,500 entries per folder.

| System | Directory under HOME | Notes |
|---|---|---|
| NES | roms/nes | .nes files, iNES 1.0 mappers 0–4 and 7 |
| Game Boy and Color | roms/gb and roms/gbc | .gb and .gbc files, SameBoy 1.0.5 with its open boot ROMs |
| Atari 2600 | roms/a26 | .a26 files, z26. A fires, Start resets, Select changes mode |
| Mega Drive | roms/md | .md files. X, A and B map to A, B and C. NTSC |
| SNES | roms/sfc | .sfc files. A, B, X, Y and shoulder buttons |

The last two systems use separate engines in HOME/pinstant. Build megadrive.arm and snes.arm using the respective r40/build.sh scripts in the engine repositories and verify their digests against cart_player.c. The player checks each binary before jumping to it. The other cores are built into the firmware. X pauses NES, Atari and Game Boy titles. No cartridge saves persist after exit.

## What runs

The original Boot0 and U-Boot bring up DRAM and the LCD. A branch at the start of the goodluckOS kernel payload starts Pinstant first. It runs on one core with its own stack, translation table, caches, VFP/NEON, exception handling, 176 MiB heap, GPIO input, framebuffer pair, clock and read-only MMC0/FatFS access. On exit the port restores the display, pins and CPU state and continues at the next Linux entry instruction. The vendor loader is still required.

This uses the actual dashboard UI, SDK gamepad event code, Pinstant kernel drawing, fonts and libc, PGL front end, NES engine and C Snake game. The dashboard uses a CPU rasterizer for orthographic quads. The Mali GPU, blur effects, native audio, network, account, store operations, package installation, native USB and persistent saves are unavailable. Some upstream controls for offline features remain visible. SD free space uses the FAT32 FSInfo hint. Snake can load independently from the card with an embedded fallback. See [native games](games/README.md) for the ARMv7 package builder and supported SDK subset. AArch64 Pi packages cannot run directly. Only trusted code belongs in this single-address-space build.

## Verification

The cartridge checks found visible output for all 32 Store games across six formats. They sampled 160–360 frames per title and do not verify complete gameplay. The handheld scripted build launched both games from the dashboard, exercised all tabs, read the 24,592-byte cartridge over MMC, reproduced the host NES frame hash 7aacf137 after 60 frames, and replayed a saved state. It measured 55.69 fps for this short unthrottled NES test. Snake received four synthetic pad events, rendered 14 frames and wrote 16 bytes to its memory save. That launch and run took 0.978 seconds. The installed interactive build's second dashboard frame took 41.99 ms. These short measurements include no sustained gameplay benchmark.

The original two-game dashboard checksum was 6db74e2c. The build with 32 Store cartridges, Starline, Snake and Pulse produced ccdf6042. The automatic timeout, return to Puppy and USB serial were verified on the installed card. Final button sequences were tested in emulation. Physical controls were previously confirmed on the first native test. Preview PNGs come from emulator framebuffers.

The 16 MiB slot at offset 84 MiB has SHA-256 27e059cd6b57dff6647b525c4d7712ac02e698a07625280621c54af17e988200. The original 52 GB card and its backup are separate. No full backup of the spare 8 GB card was made.

## Recovery

Use native/R40-Pocket-recovery.zip or the extracted native/Pocket-recovery folder. With the R40 shut down, insert the 8 GB card in the Mac. Run Restore-goodluckOS.command to remove the pre-boot port or Install-Pocket.command to put it back. Wait for verification and ejection. Both check media identity, partition sizes and a known slot hash. HOME and the Linux app remain intact. Unknown or interrupted writes require manual assessment. The scripts were syntax checked and the slot logic was tested against a regular file, including refusal on a bad hash. The physical restore was not run. Older first-boot commands only recognise their own build.

## Build without a private recovery image

Run from the Pinstant superproject on Linux. Use Python 3 and Zig 0.13.0.
The binary-only mode stops before packaging the owner’s Linux image.
The simulator enters the payload at its real address and intercepts the
return to the loader. It does not test the original Linux handoff or
produce a file suitable for writing to a card.

~~~sh
git submodule update --init kernel dashboard sdk projects/nes-engine projects/megadrive-engine projects/snes-engine
git -C projects/megadrive-engine submodule update --init --recursive vendor/clownmdemu
python3 -m pip install --target .tool ziglang==0.13.0 unicorn pyelftools Pillow
export PYTHONPATH="$PWD/.tool"
bash projects/megadrive-engine/r40/build.sh
bash projects/snes-engine/r40/build.sh
bash kernel/r40/pocket/build.sh pocket --binary-only
for mode in auto skip dash play card snake; do
  python3 kernel/r40/pocket/test.py pocket "$mode" --binary-only || exit 1
done
~~~

For module tests supply the exported snake.r40 path after the mode
(module, damaged or invalid), before --binary-only. Keep the private boot
image out of version control.

## Reproduce in the R40 workspace

Use the Pinstant superproject pins. The NES engine can reside at nes or projects/nes-engine. The R40 workspace also has the device-specific port/console.py serial helper, native/first-boot/test.boot and boot-region.command for deployment and recovery. The workspace contains Zig 0.13, Python 3 modules in .tool, the original goodluckOS image and native/first-boot/restore.boot. Build one target at a time.

```sh
export PYTHONPATH=.tool
P=kernel/r40/pocket
bash "$P/build.sh" pocket
python3 sdk/tools/pin.py build sdk/games/snake --profile r40
mkdir -p native/pocket/games
cp sdk/games/snake/build/r40/snake.r40 native/pocket/games/
python3 "$P/games/build.py" pulse Pulse "$P/games/pulse.c"
for mode in auto mounted skip dash play snake keys card module damaged invalid pulse installed
do
    python3 "$P/test.py" pocket "$mode" || break
done
bash "$P/build.sh" bench
python3 "$P/verify.py"
bash "$P/build.sh" standalone
python3 "$P/test.py" standalone
```

The card test supplies synthetic sectors to the ARM binary, checks sorting and filtering and launches a second copy of the test ROM via the UI. Mounted mode only sets card status for visual comparison. The standalone payload contains no Linux fallback and is emulator-only. It has been tested through its first dashboard screen. Do not write .boot files as whole card images.

With this same unit running goodluckOS, USB serial free, charging and Puppy idle, the following commands **update the card and reboot it**. Use the interactive target to finish. Let it time out for the report.

```sh
export PYTHONPATH=.tool
python3 kernel/r40/pocket/deploy.py pocket
python3 kernel/r40/pocket/report.py
python3 kernel/r40/pocket/recovery.py
```

Deployment checks card size, board, first partition, power, USB and current slot hash. Changed blocks are staged and hashed before writes. The header is written last and the full slot read back. Keep power connected. The native code itself has no card write path. Recovery generation includes the current build and local slot history. Keep the shipped recovery zip separately before experimenting.

Hardware captures are in native/pocket/all-bench-physical.txt and all-pocket-physical.txt. The 128-word RAM report is added to the appended device tree. Words 32–43 cover startup, heap and card activity, 44–50 NES, 51–58 volume and rendering, 59–77 dashboard navigation and timings, 80–86 free space and Snake, 90–123 module and cartridge test results, and 124–127 fault recovery. The timer runs at 24 MHz.
