#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
tools=$HOME/ps101-build/tools/usr
export LD_LIBRARY_PATH="$tools/lib/x86_64-linux-gnu"
pak=${QUAKE_PAK:-out/PAK0.PAK}
test "$(md5sum "$pak" | cut -d' ' -f1)" = 5906e5998fc3d896ddaf5e6a62e03abb
boot=(-device loader,file=out/quake.bin,force-raw=on,addr=0x84000000,cpu-num=0)
if [[ -n ${PS101_L04:-} ]]; then
    # Run the virtual L04 against the packaged kernel on FAT32. As in
    # direct mode the emulated board gets its two assets via RAM.
    export PATH="$tools/bin:/usr/sbin:$PATH"
    card=$(mktemp)
    trap 'rm -f -- "$card"' EXIT
    truncate -s 45M "$card"
    mkfs.fat -F 32 "$card"
    mcopy -i "$card" out/fast.pin ::PINSTANT.BIN
    name=$(awk -F'"' '/^#define CORE_NAME/{print $2}' out/fast.h)
    mcopy -i "$card" out/quake.bin "::$name"
    boot=(-device loader,file="$card",force-raw=on,addr=0x48000000
          -device loader,file="$PS101_L04",force-raw=on,addr=0x80008000,cpu-num=0)
fi
rc=0
timeout 35 "$tools/bin/qemu-system-arm" -L "$tools/share/qemu" -machine virt -cpu cortex-a7 \
 -smp 1 -m 2048M -nodefaults -display none -monitor none -serial stdio -nic none -no-reboot \
 -device loader,file=out/glquake.arm,force-raw=on,addr=0x8a000000 \
 "${boot[@]}" \
 -device loader,file="$pak",force-raw=on,addr=0x88000000 >out/quake-test.log 2>&1 || rc=$?
test "$rc" = 124
if [[ -n ${PS101_L04:-} ]]; then
    grep -a 'PINSTANT / L04' out/quake-test.log
    grep -a 'JUMP' out/quake-test.log
    grep -a 'PINSTANT / FAST SD' out/quake-test.log
fi
grep -am25 -E 'PS101|entered the game|INPUT|PLAYER|ERROR' out/quake-test.log
python3 - <<'PY'
import pathlib,re
s=pathlib.Path("out/quake-test.log").read_text(errors="replace")
assert 'DASH focus=10' in s and 'LAUNCH QUAKE' in s and 'quake: starting' in s
assert 'player entered the game' in s and 'INPUT DOWN' in s and 'INPUT UP' in s and 'ERROR' not in s
points=re.findall(r'PLAYER (-?\d+) (-?\d+) (-?\d+)',s)
assert len(set(p[:2] for p in points))>1,points
assert 'EMU PCM NONZERO' in s, 'missing mixed audio'
print('PASS: ARM32 E1M1, movement and nonzero PCM')
PY
