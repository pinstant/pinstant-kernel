# Signed developer cartridges on PS101, PC64 and Pi 400

One signed .pcart contains shared assets and native ARMv7, x86-64 and
AArch64 code. PS101 and PC64 have built-in players. Pi 400 uses the
[installable native engine](pi/README.md) and a content package per title.
All three support engine levels 1.2 through 1.4 and 2.0. Older dual releases
still work on PS101 and PC64. Rebuild those games to include Pi code.

The current paired PC64 host identifies as a Ryzen 5 3500U. Historical
HX370 labels below predate the CPU and PCI checks. Use `pinctl cart --pc gpu`
for the connected machine. See [Vega test results](../uefi/vega/README.md).

## Full SDK games

The shared player also recognises signed PCE1 companions in the same
eight-slot library. Use the SDK staging tool on a free slot. The
dashboard checks the signature, architecture, directory bounds, image
layout and asset digest before transferring control to the selected
slice. A PS101 launch borrows the 160 MiB arena used by Quake while
Quake is idle. PC64 requests EFI pages for the session. Both preserve
the source aspect ratio. Hold both shoulders to quit or use F1 on PC.
Large saves use the L prefix with two verified 256 KiB payload slots.
The smaller S records remain unchanged. A standard PC build has no
audio output. The PS101 uses its existing bounded speaker driver.

## Play

On Home, go down to Your games and move across to a game. Choose A on
PS101 or Enter on PC. Press it again to start. B on PS101 and Esc or
Backspace on PC return to Home. Snake Pocket v5 saves its best score locally.
The other example games keep scores for the current session.

| Title | Game ID | Controls | Bytes |
| --- | --- | --- | ---: |
| Dusk Run | org.pinstant.dusk-run | Left and Right to change lanes | 12880 |
| Starfall | org.pinstant.starfall | Left and Right to collect stars and dodge rocks | 14208 |
| Tidepool | org.pinstant.tidepool | A or Enter to jump over reefs and collect shells | 17312 |
| Snake Pocket | org.pinstant.snake.cart | D-pad or arrows to steer, A or Enter to pause and resume | 27056 |
| Prism | org.pinstant.prism | Left and Right rotate, A or Enter freezes the spin | 6960 |

Sizes above include signatures and all three slices. See the
[Engine 2.0 guide](../../sdk/docs/engine-2.md) for packaging.

## Engine 2.0 audio

Tidepool v4 uses the [portable mixer](../../sdk/docs/engine-2.md#stereo-effects).
Audio is optional. The Pi 400 engine supplies HDMI audio and the PS101 SD
dashboard drives its internal speaker. Standard PC64 uses the silent path. See the
[hardware tests](AUDIO.md) for captures, driver status and RAM experiments.

## Engine 2.0 saves

Snake Pocket v5 saves its best score and rounds played at game over or
when leaving a running round. The Pi uses the game save directory.
The built-in players derive a pair of FAT names from SHA-256 of the
game ID, a NUL and the logical key. Each 4176-byte PSV1 record includes
the full owner hash, sequence, payload length and SHA-256 checksum.
Reads choose the newest valid copy. Writes target the other side and
verify it after reopening. A conflicting owner or unreadable file blocks
writes. Keep both files together when copying a save. This does not
protect the filesystem against media failure.

Run the mock storage tests from the project root.

```sh
clang -O2 -Isdk/include -Isdk/runtime/cart kernel/cart/test_saves.c kernel/src/lib/sha256.c -o /tmp/savecheck
/tmp/savecheck
```

PIN_TEST_ENGINE2=1 also plays two rounds across separate UEFI boots
and checks both physical records in the disposable QEMU disk image.

## Engine 2.0 device checks

Save upgrade, 17 December 2026. Ryzen 5 3500U confirmed generation 8
on USB (6b84029ee7c2). Snake v5 rendered 79 frames with zero PGL errors.
The cold-start persistence test ran in QEMU. Pi 400 ran the same archive
twice on V3D. Reading snake.dat after each exit showed rounds 1 then 2.
PS101 verified starter 136806F5 and core 4D2046C8.KRN via U01 with
0BE93A89 retained for rollback. ARM32 mock saves passed under qemu-arm.
On hardware Snake scored 10 via the paired pad API. After Home and a
fresh launch the title showed BEST 000010 and SCORE 000000. Mali-450
reported 87 passes and zero errors. The console returned to Home.


On 17 December 2026, PS101 verified starter 0BE93A89 and core
939D52BE.KRN with AB325131 and E30CACE6.KRN retained for rollback.
PC64 confirmed generation 7 on USB. Pi 400 installed native engine
build 5 on the existing system. Each ran Prism v3, Snake Pocket v4,
Dusk Run v2, Starfall v2 and Tidepool v2. Prism and Snake used Mali-450,
V3D and PC software PGL. The other three used the rectangle API.
Run the previous smoke test with PIN_TEST_ENGINE2=1 to also test
migration and downgrade refusal on a disposable UEFI disk.

## Engine 1.4 PGL

Engine 2.0 includes the 1.4 PGL calls. These examples now use 2.0.

```sh
python3 -B sdk/tools/pin.py cart build sdk/samples/prism out/signed/prism.pcart
python3 -B sdk/tools/pin.py cart build sdk/games/snake/cart-pgl out/signed/snake-pgl.pcart
```

Include cart_pgl.h. Check the level and size before casting the entry argument
to a pointer to const struct cart_level4. The surface field retains the 1.3 API.
Prism demonstrates a textured cube with perspective and depth. Snake Pocket
v2 uses textured and solid quads for the board and actors, then CPU text.

1. Upload textures between frames with texture(id, width, height, pixels).
   Slots 1 through 15 copy up to 128 × 128 pixels each, R G B A in byte
   order. Slot zero selects solid fill. Sampling clamps at the edges.
2. Call begin(clear) with 0xRRGGBBAA. The depth buffer clears to 1.
3. Pass triangle lists to draw(vertices, count, texture, flags). Coordinates
   are homogeneous GL clip space, with positive w and normalized UVs.
   Supply finite values and keep geometry within the viewport. Use a
   uniform tint per triangle for parity. Mali averages vertex colors.
   CART_DEPTH enables less-than testing and writing, CART_BLEND enables
   source alpha blending and CART_CULL_BACK removes clockwise faces.
   The total input budget is 15,000 vertices per frame. cart_quad provides
   a top-left pixel rectangle helper. No programmable shaders or GL state API.
4. Call finish() to resolve into the 1.3 surface before CPU overlays.
   present() finishes any open pass, displays the image and samples input.
   Calls return 1 on success or 0 on failure. A failed GPU submission drops
   that frame and subsequent frames use the reference CPU path.

Run `pinctl cart status` during a game to see the active backend, completed
passes and errors. PS101 uses the Mali-450 path shared with Quake. PC64
uses PGL software rasterization with GOP output. The current display rate
is capped at 30 Hz for carts. A completed pass count is not a frame rate.

On 17 December the PS101 booted AB325131 / E30CACE6.KRN with backup
6863FA74 / 062739A8.KRN. Prism completed 405 Mali passes, Snake Pocket
789, both with zero reported errors. Quake ran between cart launches.
PC64 generation 6 was verified on USB with both games running in software.
The QEMU smoke test needs both new carts plus the original 1.3 Snake
and Tidepool builds. It checks renderer counters and rejects downgrades.

## Engine 1.3

Set `"engine": "1.3"` in cart.json. Run these from the superproject in WSL.

```sh
python3 -B sdk/tools/pin.py cart build sdk/games/snake/cart out/signed/snake.pcart
python3 -B sdk/tools/pin.py cart publish sdk/games/snake/cart out/release
```

The cart entry receives the existing API prefix. Check level >= 3 and
size >= sizeof(struct cart_level3) before casting it to a pointer to
const struct cart_level3. Draw to pixels using y * stride + x in 32-bit
0x00RRGGBB words. Present once per frame. On return, delta_us is elapsed
time in microseconds and held, pressed and released describe the new
sample. The initial sample and delta are zero. Direction bits are 1 up,
2 down, 4 left and 8 right. A uses 16. Return when held includes 32
so B and the remote Home command can exit. PS101 converts to RGB565
and PC64 scales using GOP. Both target 30 Hz.

Level 3 supports writable static data and zero-initialized globals in
the fresh private image copied on every launch. These bytes count toward
the size limit. Runtime relocations and GOT references remain unsupported.
Snake Pocket shares board_state.h and rules.h with the original SDK game.
The legacy 1.3 cart uses a compact renderer and omits sound, persistent scores and demo AI.

## Build a new game

Use the superproject root in Ubuntu or WSL with Clang, LLD, Python 3
and OpenSSL. Copy sdk/samples/tidepool to a new project. Change the ID,
title and description in cart.json. Bump the positive integer version for
each release. For art choose font (448 bytes), sheet (688 bytes), or
binary for your own nonempty assets.bin with length divisible by 16.

```sh
python3 -B sdk/tools/pin.py cart build sdk/samples/tidepool out/signed/tidepool.pcart
python3 -B sdk/tools/pin.py cart publish sdk/samples/tidepool out/release
```

Publish creates a local versioned .pcart and a JSON file with its digest.
It refuses to replace a release with changed bytes. This is a private
developer workflow. The public Store and its review process are separate.

Both installed dashboards trust the same public key. The matching private
key is in ~/.config/pinstant/cart-signing.pem on the Ubuntu build host,
mode 0600. Keep a private backup outside the repository. Losing the key
requires updating both dashboards to trust a replacement before new games
will run. Use `pin.py cart init` only for a new kit. Export PIN_CART_KEY
with the absolute PEM path when rebuilding these dashboards. The builds
embed the public modulus only. Omitting that variable builds the original
profiles without this feature. The PS101 package build also needs the
existing verified GLQUAKE.ARM as PS101_INSTALLED_ENGINE for kernel-only
upgrades. Pass both variables through WSLENV when packaging from Windows.

## Install and run over the LAN

Use PowerShell in the superproject with the paired PC key or a PS101
USB-paired Wi-Fi session. After a handheld reboot, play offline or pair
again with kernel/ps101/wireless.py for network tools. Keep this on a
trusted LAN. The handheld uses a session bearer token over HTTP.

```powershell
$ctl = 'sdk/tools/pinctl/pinctl.py'
$file = 'out/release/org.pinstant.tidepool-1.pcart'
python -B $ctl --host 192.168.0.10 cart run $file
python -B $ctl --host 192.168.0.10 cart --pc run $file
```

Use the current address if DHCP changes. With either transport, use
`install FILE` to install without launching, `list` for installed IDs,
`launch ID` to play, `status` for active ID and frame count, `home` to
leave a cart, `reload` to rescan storage, and `uninstall ID` to remove it.
Stay on Home for installs and removals. A run installs persistently, then
waits for the first rendered frame. These commands manage native developer
carts only. Quake still uses its existing provider and separate data.

## Format and storage

The fixed 384-byte PCT2 header contains the total size, version, engine
requirement and bounded ASCII metadata. A PCRT payload follows and a
256-byte RSA-2048 PKCS#1 v1.5 SHA-256 signature covers both. The engine
checks all slice layouts, alignment, features and entry bounds. Code
runs with full firmware privileges. Sign only reviewed source. Native
carts have no sandbox. All levels expose buttons, rectangles,
presentation and immutable assets. Games use a 320 × 240 surface.
Engine 2.0 adds services and capability checks.

Each volume supports eight slots. Each signed cart can use up to 8 MiB
by default. The paired limit command returns the build's maximum in bytes.
Earlier dashboards accept at most 32 KiB. Larger files require universal
Engine 2.0 carts and Store format API 3. The player stages a single bank
at a time and keeps only shared assets and local code during play. Each slot
alternates between two root files named PCT00A.DAT through PCT07B.DAT.
Each record stores a SHA-256 digest, sequence number, slot, byte count
and signed package or removal marker. Filesystem names never come from
user IDs. Readback checks the new record before changing the live index.
A torn record can fall back to the previous valid generation. Removal
is logical and leaves the older bank on disk. This cannot protect against
general FAT damage. Avoid unplugging during writes.

PC64 uses its EFI boot volume. PS101 restricts writes to the tested
spare card geometry and volume serial and verifies each written sector.
The starter and Quake reader remain read-only. U01 recovery and L04 are
unchanged. A new SD card will need its own validated write configuration.

## Engine 1.3 hardware checks, 17 December 2026

PS101 starter 6863FA74 loads 062739A8.KRN with D1AABEED and 98279FF0.KRN
retained for rollback. HX370 confirmed USB generation 5 with build
676045a844fc277913243f11843dac615a9f75c9aa19938530249346a1ad1e4e.
Both launched all four games. PS101 steering, pause, resume and B were
tested via remote pad. The physical HX370 has yet to be cold booted.
The PC smoke test below now also requires out/signed/snake.pcart.

## Engine 1.2 bench record, 17 December 2026

* PS101 starter D1AABEED loads 98279FF0.KRN. Backup 42A567C3 loads
  0076AE7E.KRN. Both starters and kernels are retained in the PC boot
  mirror. The game releases are separate in out/release.
* HX370 USB generation 4 starts build
  5c298d86581afc504d1cb79f8dfa97a8845b5e382720e71cf29de4861344a90d.
  Verified loading from USB by reverting a temporary trial back to the
  confirmed build. A physical power cycle is still unverified.
* Both hardware dashboards installed all three, rejected a changed
  manifest, removed and reinstalled Starfall and launched Tidepool.
  The PS101 rebooted from SD, launched Tidepool via the dashboard,
  scored four points using remote pad input and returned to Home.
  Quake reported 71.6–71.7 fps in the opening room after loading.
* Run `bash kernel/cart/check.sh` to compare 125 frames per game across
  x64 and emulated ARM. With a signed EFI build in native/uefi/EFI
  and its signed Tidepool in out/signed, run
  `python3 -B kernel/cart/smoke_shelf.py` with the PC64 QEMU environment.
  It checks tampering, truncation, replacement, cold boot, fallback and
  uninstall on a disposable USB image. The PS101 test-install.py suite
  checks interrupted kernel upgrades and free-space consistency.
