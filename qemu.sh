#!/usr/bin/env bash
# qemu.sh - run the boot logo under QEMU for fast iteration.
#
#   ./qemu.sh             # build the QEMU kernel variant + boot (serial to stdout)
#   ./qemu.sh --no-build  # skip rebuild, reuse build/kernel8-qemu.elf
#   ./qemu.sh --gdb       # start a GDB stub (tcp:1234) and open gdb-multiarch
#                         #   with breakpoints on the render loop
#
# QEMU's raspi3b models the BCM2835 peripheral layout at 0x3F000000 (not the
# real Pi 4's 0xFE00000000) and exposes the PL011 UART0 at 0x3F201000, so the
# QEMU kernel variant overrides PERIPHERAL_BASE / USE_PL011 / UART0_BASE.
# The same source builds for the real Pi (see build.sh) with the 64-bit base.
set -euo pipefail
cd "$(dirname "$0")"

ZIG="${ZIG:-$HOME/tools/zig/zig}"
[ -x "$ZIG" ] || ZIG=/state/home/tools/zig/zig

# QEMU + GDB live in a local prefix (installed without root).
QEMU_PREFIX="${QEMU_PREFIX:-$HOME/.qemu-setup/root}"
QEMU="$QEMU_PREFIX/usr/bin/qemu-system-aarch64"
GDB="$QEMU_PREFIX/usr/bin/gdb-multiarch"
[ -x "$QEMU" ] || { echo "QEMU not found at $QEMU (set QEMU_PREFIX)"; exit 1; }
# QEMU's shared libs are in the extracted prefix.
export LD_LIBRARY_PATH="$(find "$QEMU_PREFIX" -type d -name x86_64-linux-gnu 2>/dev/null | tr '\n' ':')${LD_LIBRARY_PATH:-}"

do_build=1
do_gdb=0
QEMU_ARGS=()
for a in "$@"; do case "$a" in
    --no-build) do_build=0;;
    --gdb)      do_gdb=1;;
    *)          QEMU_ARGS+=("$a");;
esac; done

if [ "$do_build" = 1 ]; then
  echo "== building QEMU kernel variant ($ZIG) =="
  # -g -O0: line numbers + no inlining so `s`/`n` step sensibly.
  # -g pulls Zig's ubsan runtime, which references getauxval() -- a libc symbol
  # we don't have. Provide a trivial stub (QEMU never calls it) so the link
  # stays bare. Kept in build/ so it doesn't pollute the source tree.
  cat > build/qemu-stub.c <<'EOF'
void *getauxval(unsigned long type) { (void)type; return 0; }
EOF
  "$ZIG" cc --target=aarch64-linux-gnu \
    -g -O0 -ffreestanding -nostdlib -nostartfiles -Wall -mcpu=cortex_a72 \
    -DPERIPHERAL_BASE=0x3F000000UL -DUSE_PL011 -DUART0_BASE=0x3F201000UL \
    -Isrc/kernel -Isrc/font \
    build/qemu-stub.c \
    src/boot/boot.S src/kernel/kernel.c src/kernel/io.c src/kernel/mb.c \
    src/kernel/fb.c src/kernel/draw.c src/kernel/logo.c src/kernel/recovery.c \
    src/kernel/sine.c src/font/font.c \
    -Wl,--gc-sections -T link.ld -o build/kernel8-qemu.elf
  "$ZIG" objcopy -O binary build/kernel8-qemu.elf build/kernel8-qemu.img
  echo "== done: build/kernel8-qemu.elf ($(wc -c <build/kernel8-qemu.elf) bytes) =="
fi

# -kernel takes the ELF (loads at 0x80000 per link.ld).
# GPPUPPDN0 (+0xE4) isn't modeled by QEMU's bcm2835_gpio -> harmless "Bad offset e4".

if [ "$do_gdb" = 1 ]; then
  [ -x "$GDB" ] || { echo "gdb-multiarch not found at $GDB (set QEMU_PREFIX)"; exit 1; }
  echo "== booting under QEMU (raspi3b, 1G) + GDB stub on tcp:1234 =="
  echo "== serial -> build/qemu-serial.log  (tail -f it in another shell) =="
  # Start QEMU in the background, paused at _start (-S), stub on -s.
  "$QEMU" -M raspi3b -m 1G -display none \
    -serial file:build/qemu-serial.log -monitor none \
    -s -S -kernel build/kernel8-qemu.elf "${QEMU_ARGS[@]+"${QEMU_ARGS[@]}"}" &
  QPID=$!
  trap 'kill $QPID 2>/dev/null' EXIT
  # Give the stub a moment to bind, then hand the terminal to GDB.
  sleep 0.5
  echo "== opening gdb-multiarch (breakpoints preset; 'c' to run, 's' to step) =="
  exec "$GDB" -q -x qemu.gdb build/kernel8-qemu.elf
else
  echo "== booting under QEMU (raspi3b, 1G, serial on stdout) =="
  exec "$QEMU" -M raspi3b -m 1G -display none -serial stdio -monitor none \
    -kernel build/kernel8-qemu.elf "${QEMU_ARGS[@]+"${QEMU_ARGS[@]}"}"
fi
