# Pinstant PC64 LAN preview

The current paired test PC reports Ryzen 5 3500U and Radeon Vega.
Earlier model labels reflect the expected machine. Run
`pinctl cart --pc gpu` to identify a host and check display timings
while a cart runs. The [Vega bring-up record](vega/README.md) covers
the direct display path, GPU state and offline scratch test.

The GMKtec HX 370 passed wired DHCP, paired discovery, authenticated status,
a RAM-only deployment and a return to the USB image. The test transferred
the original build, followed by a distinct full dashboard build confirmed
to the first USB slot. Cold boot recovery has been tested in QEMU with OVMF. See [issue 23](<forgejo>/madninjaskillz/pinstant/issues/23)
and the [one-time USB instructions](USB.txt).

## Build on Linux x86-64

Use Clang, binutils, GNU-EFI and Python 3 in the Pinstant superproject.
The test setup on Ubuntu 22.04 also uses mtools, qemu-system-x86, ipxe-qemu,
OVMF and Pillow. Run Pocket and PC builds sequentially since both generate
the Starline cartridge.

~~~sh
git submodule update --init kernel dashboard sdk projects/nes-engine
bash kernel/uefi/build.sh
python3 kernel/uefi/package.py
python3 kernel/uefi/smoke.py
python3 kernel/uefi/smoke_lan.py
TEST_LIVE_STORE=1 python3 kernel/uefi/smoke_store.py
~~~

EFI_PREFIX defaults to /usr. EFI_LIB defaults to its lib directory.
Use a Debian-style GNU-EFI prefix for its packaged copyright notice.
Set OVMF to a combined OVMF.fd and IPXE_ROM to efi-e1000.rom if needed.
The LAN smoke test uses disposable keys, a virtual disk and QEMU user
networking with local TCP and UDP forwarding on 127.0.0.1 port 27802.
TEST_PORT overrides the test port. No host disk devices are connected.

## Store and keyboard

The PC dashboard uses libpinshell and libpinsys for catalogue, search, details,
art and Store settings. It starts with the SDK default over wired DHCP and
DNS. The kernel TLS client checks names, certificate chains and dates with
the SDK Mozilla roots, firmware time and hardware randomness (RDRAND).
Check the firmware clock if HTTPS fails. Pairing only enables deployment.

Use Settings > Stores > Add a store. Press Enter to edit, Backspace to
correct and Enter to check. Escape leaves the field without submitting it.
The firmware delivers printable ASCII and editing keys directly to the
active field. Game and navigation shortcuts resume after editing.

The boot volume keeps two checksummed copies of the Store list in
EFI/PINSTANT/STORES.A and STORES.B. Treat both as private because a
sign-in can save an account token. The cartridge tree stays read-only.
Package installation is disabled pending a compatible PC package loader.
Use pinctl pc status for the default Store status and current result count.

smoke_store.py types a loopback test server address into a disposable VM,
adds it, then boots without a deployment key to verify persistence.
TEST_LIVE_STORE=1 also checks for a nonempty default HTTPS catalogue.

## Pair once

The default native/Pinstant-PC64-USB.zip has no key and cannot accept deployments.
A private kit for a specific PC includes a random 32-byte key. Keep both
the kit and client key out of Git and off the public Store. Generate on
the machine that will run pinctl or specify the intended key path.

~~~sh
python3 kernel/uefi/package.py --pair ~/.config/pinstant/pc64.key --out ~/Pinstant-PC64-LAN-USB.zip
~~~

For a Windows client building from WSL, use the Windows user's .config
directory under /mnt/c/Users and copy only the private kit to that user's
Downloads. Use a separate key per console. Change the key on the stick
and client if the private kit is ever shared. The boot drive stays plugged
in. The loader and factory application do not change over the network.

## Push builds

Use the Python SDK client from this revision. On Windows use python in
place of python3. The client defaults to ~/.config/pinstant/pc64.key and
paired broadcast discovery. PINCTL_PC_KEY or --key after the action
selects another key. Set PINCTL_PC_HOST or use --host before pc when
broadcasts are blocked. Use the DHCP address visible on the dashboard.

~~~sh
python3 sdk/tools/pinctl/pinctl.py pc status
python3 sdk/tools/pinctl/pinctl.py pc deploy native/Pinstant-PC64-USB.zip
python3 sdk/tools/pinctl/pinctl.py pc deploy native/uefi/EFI/PINSTANT/BASE.EFI --trial
python3 sdk/tools/pinctl/pinctl.py pc confirm
~~~

With --trial, pc revert returns to the previous image immediately.
Power cycling also discards an unconfirmed trial. Default deploy waits
for the requested hash, the dashboard and the authenticated network
service before confirming the build and checking status again. While a
game is running the client can query status but cannot switch builds.
Only the PC application is transferred. Keep the flash drive attached.

## Boot and recovery

The EFI/BOOT/BOOTX64.EFI boot manager starts EFI/PINSTANT/BASE.EFI or
the newest valid A.PIN or B.PIN record. It provides a small versioned
handoff through LoadedImage.LoadOptions. The running application downloads
the candidate into firmware pool memory. The manager passes the verified
buffer to [UEFI LoadImage and StartImage](https://uefi.org/specs/UEFI/2.10/07_Services_Boot_Services.html).
A trial can be discarded without writing the candidate to USB. The client
confirms the exact running SHA-256. The manager writes a blank header and
payload to the inactive slot, flushes the data, writes a checksummed
generation header, flushes again and checks the file by reading it back.
It never writes an internal partition or changes boot order.

A corrupt slot falls back to the preceding valid slot or the factory
image. Press F9 at startup for the original image when updates are
installed. This bypass is for one boot. Use it to deploy a replacement
if a confirmed build can no longer reach the LAN.

## Transport and display

The PC uses [UEFI Simple Network Protocol](https://uefi.org/specs/UEFI/2.11/24_Network_Protocols_SNP_PXE_BIS.html)
and the Pi kernel's polling lwIP stack. It requests firmware Ethernet
drivers, handles up to two interfaces and uses DHCP. PCNET001 accepts
one local IPv4 connection at a time on TCP 7801. UDP 7801 supports
paired discovery. Every request uses a per-connection challenge and
HMAC-SHA256. The client verifies the console and the payload digest is
authenticated before activation. Transfers are unencrypted. Use only
on a trusted LAN. The key itself is never sent. The unsigned preview
does not protect against someone modifying the USB stick directly.

The standard dashboard and Snake render at 1920 by 1080 through a CPU rasterizer.
GOP prefers that mode, then 720p, then another widescreen mode, with
aspect-preserving scaling as needed. Cartridge output and the keyboard
test retain their original 4:3 aspect. UEFI supplies keyboard events,
so held keys and combinations can differ from a USB gamepad. These
builds still lack Radeon acceleration, Wi-Fi, sound, persistent game
saves, gamepad drivers and Store installs. PC-native games must be
compiled for the PC runtime. ARM executables are incompatible.
