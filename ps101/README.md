# Pinstant on PS101

This development profile boots the Pinstant Dashboard and launches a
separate GLQuake engine with the shareware episode. It runs bare metal on
the MT6592. All measurements below are from the bench handheld.

## Dashboard size

The PS101 starts at 200% UI scale. Choose Settings > Theme > UI scale
and press Left or Right for 25% steps between 100% and 200%. A cycles
the values. Tabs, icons, focus rings and text resize together. Games
keep their own resolution. SD builds with cart storage save the choice
in PINUI.DAT on the supported bench card. RAM trials are temporary.

## Play

Hold **A** on Play until the game starts. The D-pad moves forward and back and turns left
and right. **A** fires, **B** jumps, **Y** cycles weapons and **X**
confirms menu choices. **Start** opens the Quake menu. **L1** and **R1**
strafe. Hold **L1 + R1 together** to exit to the dashboard. The session
and progress disappear on exit. The sticks and persistent Quake saves are unavailable. GLQuake v3
uses the SDK audio stream with firmware services v3.

From Home, **Select** opens [Wi-Fi](handheld/WIFI.md). Connect to a visible
2.4 GHz WPA2-Personal network using the D-pad and on-screen keyboard.
For developer access, pair instead over trusted USB with `python wireless.py "SSID"`.
After setup, unplug USB and use `pinctl --host <IP> status`, `perf`,
`shot`, `pad` and `release` over Wi-Fi. Select shows the address while
connected. Choose **Disconnect** with **A** or return with **B**. Pair again after each
restart. Store downloads and remote deployment remain unfinished.

## Repeat a RAM session

The bench device has the L04 loader in normal boot and U01 in recovery.
Hold Volume Up at startup, release at the boot menu, select Recovery and
confirm with Volume Down. Use USB with a trusted PC. U01 executes
unauthenticated native code. No Fastboot or unlock is needed.

The SDK, kernel and dashboard must be checked out together. The tested
Windows setup uses Python 3, pyserial, zstandard and Ubuntu WSL. The
toolchain is GNU Arm Embedded GCC and binutils on PATH or extracted
under `~/ps101-build/tools/usr`. The optional PC test uses
`qemu-system-arm` and its share directory under the same prefix.
The interactive PC viewer also requires Pillow and tkinter. Clang 14,
LLD and LLVM objcopy are used only for the U01 probes.

Run these commands from the Pinstant superproject root.

```powershell
python sdk/tools/pin.py profiles
wsl.exe -d Ubuntu --exec python3 sdk/ports/quake/package_engine.py
python sdk/tools/pin.py package kernel/ps101 --profile ps101
python kernel/ps101/store_cart.py
python kernel/ps101/handheld/ram.py
```

The first full upload takes about 3½ minutes. The sender checks whether
the previous game data survived a warm restart and reuses it only after
a full checksum match. The dashboard starts with Play selected.
The optional `python kernel/ps101/handheld/keyboard.py` window supplies
keyboard controls. Close it before reopening the serial port for tests.
After building, [Quake USB.cmd](handheld/Quake%20USB.cmd) combines the
Store data check, upload and keyboard window.

## Shared SDK and platform code

The profile is registered in `sdk/profiles/ps101.json`. The SDK builds
the shared dashboard, shell adapter, PGL front end and the source list
from `sdk/ports/quake/pin.json`. The separately linked provider uses
the SDK's `PIN_GLQUAKE_ENGINE` mode, `pin_main` and `pin_engine_launch`.
The board supplies input events, time, logging, the game filesystem and
presentation. Only this subset of the SDK works. The module is a
fixed-address ARMv7 hard-float image. The R40 Pocket import table and
Pi 400 AArch64 executable format are incompatible with this runtime.

Build the shared GLQuake package before preparing a card. The firmware
builder extracts the ARMv7 member from the local v3 archive. The Pi 400
uses the AArch64 entry from the same archive. Both request quake-pak API 1.
The board supplies stereo PCM stream services and converts 22050 Hz to
48000 Hz for the internal speaker. A missing audio service allows silent play.

The cart importer checks both provider members and reads the pinned v8
[Quake package](https://pinstant.ezmuze.co.uk/api/v1/games/com.idsoftware.quake/update?from=0).
It extracts the original `id1/pak0.pak` and records a local cart descriptor
in `out/cart.json`. No game data ships in the firmware ZIP. Keep downloaded
packages and game data local. Existing v2 cards need a matched firmware
and provider replacement. Kernel-only updates preserve the old provider.

Keep the matching firmware and provider together. The kernel checks the
provider length and CRC before execution. The full kit is
`kernel/ps101/dist/ps101/ps101.zip`.

## Normal boot from microSD

With the card inserted, use Power alone. L04 reads a small starter
using its original one-bit driver. The starter moves out of the way,
initialises the card in GPIO mode, switches to four-bit MSDC1 and
compares sector zero against the software reader. It loads the kernel
by name and checks its CRC before jumping. The fallback paths use
one-bit MSDC1 and then GPIO. Normal boot has read-only card access.

Home starts without loading a game. On first Play the kernel reads
and verifies the provider and episode. B cancels during the episode
read. On error the launcher returns to Home. The verified game files
stay in RAM until power-off or restart, so relaunch skips this work.

| File | Purpose |
| --- | --- |
| `PINSTANT.BIN` | Small PFS1 starter loaded by L04 |
| `XXXXXXXX.KRN` | Matching raw ARM32 kernel and dashboard, named by CRC32 |
| `GLQUAKE.ARM` | Matching PGL engine |
| `PAK0.PAK` | Local Quake shareware 1.06 data |
| `PINBACK.BIN` | Previous verified kernel on the bench card |

To roll back using a reader, power down and save a copy of the card.
Keep the new kernel on the PC and copy the verified previous kernel to
`PINSTANT.BIN`. Retain the matching `.KRN` files for both active and
backup starters. Eject safely. L04 loads only the active name.
U01 recovery remains available with the card removed.

### One-time migration of the bench card

The USB installer accepts only the original bench layout with SD02
active and SD01 as backup. Build the profile and import the cart as
above, then start Recovery on the PS101. From the superproject run

```powershell
wsl.exe -d Ubuntu --exec bash kernel/ps101/card-build.sh
python kernel/ps101/install.py
python kernel/ps101/install.py --install
```

The first Python command inspects the card. The second stages the
game in RAM, writes and reads back both assets, then stages the
kernel over SD01. It switches the two directory entries in one sector,
verifies the new kernel and preserved SD02 and requests a restart.
Leave power and USB connected throughout. A failed asset write can
resume after a byte comparison of the entire saved prefix at a 128 KiB
checkpoint. A mismatched file stops installation. A power loss during
metadata writes can still damage FAT32. Inspect the card after an error.
Use `--restart` only to recheck and restart the initial migration with
SD02 as backup and the same local build.

### Signed dashboard updates from Home

On the PS101 bench card, start Pinstant normally and connect USB to the
development PC. Stay on the dashboard. Use the same RSA signing key as
the installed cart-enabled build. The Windows client uses OpenSSL in
Ubuntu WSL by default. With PIN_CART_KEY set, it uses local OpenSSL.
The private key stays on the PC.

Build with PIN_CART_KEY and PS101_INSTALLED_ENGINE pointing at the exact
on-card GLQUAKE.ARM. Then run these commands from kernel/ps101.

```powershell
python -B home_update.py --status
python -B home_update.py
python -B home_update.py --install
```

The first command reports the active starter CRC. The second verifies
the signed transfer in memory. Only --install requests a write and reboot.
The signed PS101UP1 envelope binds that choice, the expected active CRC,
the kernel-only UP01 request and the exact starter and core together.
The receiver accepts updates over USB only. A host cannot supply a helper
program or a filename. Keep the console powered throughout the update.
The installer checks the FAT layout and game dependencies, writes and
verifies the new core, stages the starter and swaps the two directory
entries. PINBACK.BIN retains the previous starter. Old cores stay on disk.
The client checks the new CRC after the device returns from SD.

Run `python3 -B test-install.py --dashboard` in the build environment
to exercise the transaction with the dashboard FatFs configuration.
Keep U01 for initial provisioning, recovery if the dashboard cannot
start, or running unsigned development tests in RAM. A RAM trial can
return to its resident monitor via the four-byte USB command `U01!`
from Home. Normal SD boots never accept that command.

### Kernel updates from Recovery

Preserve the exact installed `PINSTANT.BIN` on the PC before rebuilding.
If the engine is unchanged, build the new profile and the installer
as above. To target the verified bench provider explicitly, set
`PS101_INSTALLED_ENGINE` in WSL to the path of the existing
`GLQUAKE.ARM` before building. The script checks its SHA-256.
With U01 connected, supply the path to the **old** image.

```powershell
python kernel/ps101/install.py --kernel-from .\installed\PINSTANT.BIN
```

This checks the active kernel against the supplied CRC, validates the
backup, checks the on-card engine length and CRC and checks the episode
size. It adds and verifies the new CRC-named kernel before replacing
the backup with the candidate starter, reads it back, switches the two
entries and verifies both boot files before rebooting. Both game files
stay untouched. The launcher checks the full episode CRC on first Play.
The previous active kernel becomes the new `PINBACK.BIN`. The command
refuses a mismatched engine or active kernel. To test a different
provider, use the RAM session before preparing a new offline export.

The SD kernel has an experimental USB status and gamepad interface
with serial number `PS101SD1`. Uploads use `PS101U01` in Recovery.
For physical USB tests, with Play focused and USB connected, run
`python kernel/ps101/handheld/smoke.py --wait-sd 900`. The wait
option prevents fallback to a RAM session.

## Offline export

Use an existing empty directory as the destination. The exporter refuses
to replace files. These commands prepare the four files for the FAT32
root. Save a copy of the existing boot files before replacing them.

```powershell
python sdk/tools/pin.py run kernel/ps101 --profile ps101 --to .\empty
python kernel/ps101/store_cart.py --to .\empty
```

## On-device results, 16 December 2026

### Fast SD boot

The installed [signed cart dashboard](../cart/DASHBOARD.md) uses starter
`AB325131`, kernel `E30CACE6.KRN` and backup `6863FA74` with `062739A8.KRN`.
Keep both kernel files when copying the card.

The earlier speed benchmark used starter CRC `4E8FC7FD`, kernel `179A3F5C.KRN`
and backup `1D324FDD`. L04 now reads 13,840 bytes before the starter
takes over. L04 and U01 remain unchanged in internal flash.

| Check | Measured on the bench |
| --- | --- |
| Restart to USB dashboard detection | 20.1 s, previously 373.1 s |
| Play to first confirmed Mali rendering | 12.0 s |
| Relaunch in the same session | 1.2 s |
| Opening room after warmup | 71–72 fps, no reported GPU errors |

The USB timings include polling overhead. Both tests scanned for Wi-Fi,
launched from Home, moved forward and back, and returned to Home.
See `fast-install.log`, `fast-smoke.log` and `fast-relaunch.log`.

The [MT6592 register definitions](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/drivers/misc/mediatek/mmc-host/mt6592/mt_sd.h)
identify bit 4 of MSDC_CFG as CKDRVEN. With this bit clear the command
line toggled but GPIO125 measured no clock edges. Setting the bit
restored the clock. The [driver](fastsd.c) uses CMD17 PIO, divider 2
and hardware CRC status. The U01 installer retains the separate
software write path. The hardware driver never writes a card sector.

Run `bash speed.sh` from this directory under WSL to build the read
benchmark. Then run `python send.py out/speed.pin --run` on the U01
host. Compare `speed-compare.log` for 64 sectors per path at 13 MHz.
The eMMC test reads the same stock system sector repeatedly. The SD
tests include different access patterns and byte comparisons. These
are small reader tests, not a measurement of eMMC boot time.
Use `bash speed.sh --files` and the same send command to verify the
full engine and PAK against their CRCs as in `full-bench.log`.

### Earlier card installation

On the 8 GB FAT32 card, the first write stopped after 640 KiB of
PAK data at sector `0x4932`. The revised helper waited longer for
the card, verified the saved prefix and resumed at `0xA0000`.
The PS101 verified both assets and installed kernel CRC `09EF1344`.
It separately verified that kernel and SD02 backup CRC `55AEEC9C`
before restarting. The owner saw Home after the normal boot.
L04 and U01 were left unchanged. No PC upload was used after restart.

The owner launched Quake from the card. Down failed in both the game
and its menu. A U01 test measured keypad row 0 bit 13 twice for Down,
instead of row 1 bit 4. The other three D-pad readings matched.
To repeat the five prompts on a connected U01, use
`wsl.exe -d Ubuntu --exec bash kernel/ps101/handheld/probe.sh -DDPAD`
then `python kernel/ps101/send.py kernel/ps101/out/profile.pin --run`.
Hold each indicated direction until RELEASE. The probe only reports
signals and returns to U01.

Windows rejected the USB device descriptor of `09EF1344` both at
startup and on reconnect. Kernel `1D324FDD` corrects the Down input,
starts USB after checking the assets and polls endpoint zero during
enumeration independently of the dashboard frame rate. The first
update attempt found DAT0 low and stopped before writing. A later
read confirmed the card contents and the retry verified `1D324FDD`
with `09EF1344` in `PINBACK.BIN`. SD02 remains archived on the PC.

On 16 December, Windows detected `PS101SD1` on COM23 after 373.1 s.
The SD test reported Home at 58.9 fps, six networks discovered, a
successful launch, Mali rendering at 71.5–72.1 fps in the opening
room once settled, and no GPU errors. USB gamepad input moved the
player from Y = −352 to −244 and back to −377 before returning Home.
The owner confirmed physical Down and battery boot. See `out/sd-smoke.log`
and `out/sd-controls-retry.log` on the bench or in the handoff.

### Earlier RAM tests

* Both display layers report 640 × 480 RGB565, pitch 1280. The game
  uses 320 × 240 with integer 2× scaling. The dashboard is letterboxed
  at 640 × 360. Clearing the keyed plane at 0xbfa2c000 removes the LK
  boot menu. The primary plane is at 0xbf900000.
* The [12 keypad assignments](handheld/controls.h) were measured on this
  device. Initial dashboard navigation and Quake input were confirmed
  with the physical controls. The final launch, movement, return and
  relaunch tests used USB input through the same action map.
* The R40 Pocket quad rasterizer rendered Home at 58.8–58.9 fps.
  GLQuake reached 71–72 fps on the [Mali-450 backend](handheld/MALI.md)
  in the opening room of E1M1. The software path reached 12–14 fps
  in the same view. Measurements use short windows of ten submitted
  frames on the 13 MHz GPT clock. Panel refresh and performance
  elsewhere in the game can differ.
* The GPU passed pixel comparisons for a clear, textured copy and
  textured triangle. Movement, turning, the menu overlay, repeated
  launches, returning to Home and USB return to U01 were tested.
  The backend supports a subset of Quake's material effects.
* The MT6592 loaded its own stock radio firmware from eMMC. Multiple
  scans completed from the dashboard and found six or seven network
  names in the test location. No network was joined.

The [MT6592 power controller](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/arch/arm/mach-mt6592/mt_spm_mtcmos.c),
[display formats](https://github.com/manjotsidhu/android_kernel_mediatek_mt6592/blob/23598b0547249a25d56eec8c82f924a8f6ac6843/drivers/misc/mediatek/dispsys/mt6592/ddp_ovl.c)
and [Lima processor IDs](https://github.com/torvalds/linux/blob/v6.12/drivers/gpu/drm/lima/lima_pp.c)
are reference sources for the register measurements.

## Verification

```powershell
python -m pytest -q sdk/tests/tools/test_profiles.py sdk/tests/tools/test_ps101.py
wsl.exe -d Ubuntu --exec bash kernel/ps101/handheld/test.sh
python kernel/ps101/handheld/play.py --test
```

The QEMU test drives Play and checks E1M1 player movement. The viewer
captures the framebuffer into `out/dash.png` and `out/virt-check.png`.
To exercise the packaged kernel through the loader as well, set
`PS101_L04` in WSL to the absolute path to L04's `virt.bin` when running
`handheld/test.sh`. It reads the kernel from a temporary FAT32 image.
Both QEMU modes supply the provider and episode in RAM.
With a USB RAM session on Home, Play focused and the keyboard window
closed, run `python kernel/ps101/handheld/smoke.py` to exercise the
Wi-Fi scan, launch, Mali counters, player movement and return to Home.
Local hardware transcripts include `out/ps101-sdk.log`,
`out/quake-live.log`, `out/mali.log` and `out/wifi.log`.

After building the installer, run
`wsl.exe -d Ubuntu --exec python3 -B kernel/ps101/test-install.py`
to check the FAT32 migration on a temporary image. This requires a C
compiler, dosfstools, mtools and the original heartbeat packages.
Outside the bench checkout, set `PS101_SD01` and `PS101_SD02` in WSL
to their absolute paths. The test checks package CRCs, conflicting
assets, sector write failures, resume, file contents, both boot entries
and a read-only filesystem check. It has no access to the handheld.
