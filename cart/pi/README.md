# Pi 400 native engine

Engine package build 8 supports Engine 2.0 and cart format APIs through 4 on AArch64 using the
SDK V3D 4.2 backend. The Pi dashboard installs the engine once. Universal PCT2
games use the same signed .pcart on PS101 and PC64. API 4 also accepts
signed PCT3 games built for the full Pi SDK. The player checks the
signature, identity, version and relocation bounds before entering the
game with its own SDK heap. The kernel supplies game and save roots. Games run native code with engine privileges.
Only sign trusted sources. The engine embeds the public key selected
by the SDK during the build.

From the superproject in Linux or WSL with the SDK toolchain, OpenSSL,
llvm-ar, zstd and the existing cart signing key available, run

```sh
python3 -B sdk/tools/pin.py cart publish sdk/samples/prism out/engine2
python3 -B sdk/tools/pin.py cart publish sdk/games/snake/cart-pgl out/engine2
python3 -B kernel/cart/pi/build.py out/engine2/org.pinstant.prism-3.pcart out/engine2/org.pinstant.snake.cart-5.pcart
bash kernel/cart/pi/check.sh
```

The check needs qemu-arm and qemu-aarch64. It compares 125 frames of
Dusk Run, Starfall and Tidepool against native x86-64 and exercises
invalid slice lengths and entry offsets. Run the original dual test
separately with `bash kernel/cart/check.sh`.

Set PIN_CART_SOURCE_URL to the corresponding source URL before building
the GPL engine for the Store. The packaging arguments here assume the
included MIT examples. For other creators use the SDK cart package command.
Use `pinctl deploy-app` on the engine archive in out/engine2/store
first, then each game archive. Wait for the dashboard to finish installing
each package. Launch from Home or use `pinctl launch org.pinstant.prism`.
Press A to pause and B to exit. No kernel replacement is needed.

The Pi test ran headless. In `pinctl logs --all`, PCART records the
resolved 320×240 surface hash and centre pixel every 150 frames. Prism
v2 changed hashes while spinning and held the same hash at frames 600
and 750 after A. Snake Pocket v3 changed after A and exited normally
after 785 frames. HDMI output and physical gamepad input remain unchecked.
The Pi engine stops on a failed V3D submission. It has no CPU fallback.
The 30 Hz pacing limit is intentional.
