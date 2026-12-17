# Pinstant cart libraries

For the installed PS101 and HX370 dashboards see [signed developer
cartridges](DASHBOARD.md). The rest of this document describes the
original two-game RAM test harness.

## Pinstant RAM cart library

The PS101 and HX370 development engines start with empty libraries. Each
accepts the same two standalone files from `out/cart`. No game is linked
into either engine image. The library uses two 16 KiB slots and an
allowlist generated from reviewed local builds. Installing a new title
outside that list requires rebuilding the trial engines. Switching between
approved carts does not.

| Game | File | Bytes | ARM32 and x64 startup checksum |
| --- | --- | ---: | --- |
| Dusk Run | `dusk.pcart` | 8688 | `fb67718e` |
| Starfall | `star.pcart` | 9568 | `6189d36d` |

Dusk Run is a three-lane racer. Dodge the cars. In Starfall, catch gold
stars and avoid red rocks. Missing a star or hitting a rock costs a life.

| Action | PS101 | HX370 |
| --- | --- | --- |
| Select or steer | Left / Right | Cursor keys or A / D |
| Launch, then start or retry | A | Enter or Space |
| Back to library | B | Esc or Backspace |
| Exit from library | B returns to U01 | Esc or Backspace restores the confirmed PC dashboard in a trial |

Scores reset on leaving the game. Power cycling restores the previous
installed dashboard. Keep USB connected for handheld testing. This
PS101 trial uses USB and does not start the Wi-Fi stack.

## Build and test

Run from the superproject root on Linux or WSL with Clang, LLD, QEMU user
mode, Python 3, and the appropriate system emulators and board toolchains.

```sh
bash kernel/cart/check.sh
bash kernel/cart/arm.sh
bash kernel/cart/pc.sh
python3 -B kernel/cart/smoke.py
```

The first command invokes both sample builders using
[`pcart.py`](../../sdk/tools/pcart.py). It runs the same input sequence
through x86-64 and emulated ARM32, compares 125 frames via two rolling pixel
checksums per game and generates `approved.inc` and `letters.inc`.
Reference title and play images appear as PPM files. The startup checksum
covers 320 × 240 logical pixels before conversion or scaling. The
[format notes](../../sdk/docs/native-cartridge-abi.md) describe the API.

For ARM, put arm-none-eabi-objcopy and qemu-system-arm on PATH. The
system emulator supplies the files separately in memory. On real hardware
the helper sends them over the PS101's U01 serial port after engine startup.
For the HX370, see [UEFI build dependencies](../uefi/README.md). EFI_PREFIX,
EFI_LIB, OVMF, IPXE_ROM and QEMU_DATA_DIR work as for the dashboard build.
The PC smoke test uses a disposable key and FAT image and exercises actual
authenticated cart transfers, including rejection of a changed file.

## Physical trials

Exit any previous trial first. Leave the paired HX370 on its installed
dashboard with the boot USB attached. Place the PS101 in U01 Recovery with
USB connected. Run the following on the development PC with pyserial.

```powershell
python -B kernel/cart/trial.py ps101 start
python -B kernel/cart/trial.py pc64 start
```

The PC helper uses the local paired key and authenticated discovery.
Supply `--host ADDRESS` if needed. It starts a RAM trial only. The handheld
helper verifies the transport CRC and checks for the U01 startup reply.
Both helpers exercise the library and leave the game picker open.

Once running, replace `start` with `status`, `dusk`, `star`, `home`, `test`
or `exit`. The `test` action repeats the upload and switching exercise.
It rejects a one-byte modification if starting empty, loads both unchanged
files, launches Dusk Run, switches to Starfall, returns to the picker,
relaunches Dusk Run and returns to the picker again. A launch counts after
the six reference frames match and the first live frame is presented.
The loaded and tested bitmasks use 1 for Dusk Run and 2 for Starfall.
The low eight bits of the launch count wrap after 255.

## Scope and trust

Build only trusted source. These carts run native code in the same address
space as the trial engine. Every build regenerates the list of accepted
hashes. Check the source before building. A hash detects changes after
build time and does not establish publisher identity. There is no Store
approval flow or sandbox here.

On PC, the library reuses the authenticated PC64 protocol and exposes
status, revert, cart upload and selection. Firmware deployment and trial
confirmation are disabled inside the library. The PS101 uses a physically
trusted USB connection. Neither engine writes cart files to disk. The picker
art and two titles belong to the trial launcher. The production dashboard,
persistent game installation, controller latency and accelerated PGL are
outside this experiment.
