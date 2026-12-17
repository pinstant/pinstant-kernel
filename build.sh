#!/usr/bin/env bash
# build.sh - build kernel8.img for the Pi 4 / Pi 400.
#
#   ./build.sh            multicore release (audio/network/Wi-Fi/BT on core 0;
#                         foreground on core 1, app threads opt-in)
#                         PM watchdog on: a hang resets the
#                         console after ~15 s; WATCHDOG=0 turns it off
#   DEV=1 ./build.sh      dev build for the KVM netboot rig:
#                         - boot.S arms a ~15 s watchdog (main loop feeds it),
#                           so any hang/crash reboots and re-fetches over TFTP
#                         - debug log held on screen for 20 s after init
#                         - auto-reboot every 300 s as a last-resort backstop
#
# Toolchain: Zig (ships clang/lld/objcopy) at $ZIG or ~/tools/zig/zig, else a
# system LLVM (clang + ld.lld + llvm-objcopy on PATH, e.g. Windows LLVM).
# src/doom is work in progress and not part of the kernel yet.
# The built-in Quake port is retired (OS 7.2): the packaged
# com.idsoftware.quake is the only Quake. pgl (src/pgl) stays for the
# embedded dashboard fallback.

set -euo pipefail
cd "$(dirname "$0")"

ZIG="${ZIG:-$HOME/tools/zig/zig}"
if [ -x "$ZIG" ]; then
    CC=("$ZIG" cc --target=aarch64-linux-gnu)
    LD=("$ZIG" cc --target=aarch64-linux-gnu -ffreestanding -nostdlib -nostartfiles -Wl,--gc-sections)
    OBJCOPY=("$ZIG" objcopy)
    CPU=cortex_a72
    echo "== zig $($ZIG version 2>/dev/null) =="
elif command -v clang >/dev/null && command -v ld.lld >/dev/null; then
    CC=(clang --target=aarch64-none-elf)
    LD=(ld.lld -m aarch64elf -nostdlib --gc-sections)
    OBJCOPY=("${OBJCOPY_TOOL:-llvm-objcopy}")
    CPU=cortex-a72
    echo "== $(clang --version | head -1) =="
else
    echo "No toolchain: install Zig (set ZIG=) or LLVM (clang, ld.lld, llvm-objcopy)" >&2
    exit 1
fi

# -mstrict-align: the MMU is off until mmu_init(), and Device memory faults
# on unaligned accesses.
# -fno-math-errno: no libm calls behind sqrt builtins (a freestanding
# "sqrtf" that wraps __builtin_sqrtf called itself: "b .", a hang).
CFLAGS="-ffreestanding -nostdlib -O2 -Wall -Wno-missing-braces -mcpu=$CPU -mstrict-align -fno-math-errno"
if [ "${DEV:-0}" = 1 ]; then
    CFLAGS="$CFLAGS -DBOOT_WATCHDOG -DDEBUG_HOLD_MS=20000 -DDEV_AUTOREBOOT_S=300"
    echo "   (dev build)"
elif [ "${WATCHDOG:-1}" = 1 ]; then
    # Release builds keep the boot.S watchdog armed and fed by the main loop
    # and every ABI pause point: a console with no screen or keyboard (or a
    # hung game) recovers by itself, and the next boot keeps the hung boot's
    # log (pinctl logs --previous, sys:/system/logs/).
    CFLAGS="$CFLAGS -DBOOT_WATCHDOG"
fi
# Hardware-proven split; only audio/network/Wi-Fi/Bluetooth move to core 0.
# Keep explicit environment switches and EXTRA_CFLAGS -D/-U overrides intact.
# Foreground worker support is available with SMP; apps start contexts lazily.
CONFIG_FLAGS=""
default_define() {
    local name=$1 value=$2 flag previous=""
    for flag in ${EXTRA_CFLAGS:-}; do
        case "$flag" in -D"$name"|-D"$name"=*|-U"$name") return ;; esac
        case "$previous:$flag" in -D:"$name"|-D:"$name"=*|-U:"$name") return ;; esac
        previous=$flag
    done
    CONFIG_FLAGS="$CONFIG_FLAGS -D$name=$value"
}
default_define USE_SMP "${USE_SMP:-2}"
default_define SMP_CHORES "${SMP_CHORES:-71}"
default_define USE_BT "${USE_BT:-1}"
# Test hooks for console checks (system/perf.simcrash, docs/performance.md):
# developer builds only, never in a release. PERF_TEST_HOOKS=1 ./build.sh (on with DEV=1).
default_define PERF_TEST_HOOKS "${PERF_TEST_HOOKS:-${DEV:-0}}"
[ "${SPIN_CHECK:-1}" = 1 ] && default_define SPIN_CHECK 1
CFLAGS="$CFLAGS$CONFIG_FLAGS ${EXTRA_CFLAGS:-}"
# The commit this kernel is built from: semver build metadata of a developer
# build's name ("7.1.1-dev.20261212+948f949"; ".dirty" with uncommitted src).
GIT_HASH=$(git rev-parse --short=7 HEAD 2>/dev/null || true)
[ -n "$GIT_HASH" ] && ! git diff --quiet HEAD -- src VERSION 2>/dev/null && GIT_HASH="$GIT_HASH.dirty"
[ -n "$GIT_HASH" ] && CFLAGS="$CFLAGS -DPIN_GIT_HASH=\"$GIT_HASH\""
# The OS version this tree builds (VERSION: "<integer> <semver>"; the
# environment can override both for a one-off: OS_VERSION=12 OS_VERSION_NAME=7.2.0).
read -r VER_INT VER_NAME < <(grep -v '^#' VERSION | grep -v '^[[:space:]]*$' | head -1)
VER_INT="${OS_VERSION:-$VER_INT}"; VER_NAME="${OS_VERSION_NAME:-$VER_NAME}"
case "$VER_INT" in ''|*[!0-9]*) echo "VERSION: bad package integer '$VER_INT'" >&2; exit 1 ;; esac
[[ "$VER_NAME" =~ ^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$ ]] || { echo "VERSION: bad semver '$VER_NAME'" >&2; exit 1; }
[ "$VER_INT" -ge 7 ] || { echo "VERSION: package integer $VER_INT is older than OS 7" >&2; exit 1; }
CFLAGS="$CFLAGS -DPIN_OS_BUILT_VERSION=$VER_INT -DPIN_OS_BUILT_SEMVER=\"$VER_NAME\""
echo "   OS version: $VER_NAME (package $VER_INT)${GIT_HASH:+, commit $GIT_HASH}"
echo "   config:$CONFIG_FLAGS ${EXTRA_CFLAGS:-}"
# Storage (SD card + FatFs + loader, USB system drive "1:") and networking
# (Ethernet, Wi-Fi, lwIP, HTTP, remote tools) are part of the OS: always built,
# no build switches. What can be turned off is turned off at run time in the
# OS config (system/wifi.json, system/remote.json, ...). PLATFORM_PLAN.md 3a.
for v in USE_NET USE_WIFI USE_SYSDRIVE USE_STORAGE USE_MSC; do
    eval "x=\${$v:-}"
    [ -n "$x" ] && echo "   note: $v is gone (storage and networking are always built); ignored"
done
# Remote tools service, TCP 7800 (agent B, PLATFORM_PLAN 3a). Built in with the
# network; it stays off at run time unless system/remote.json enables it.
# REMOTE_FORCE=1 turns it on without a system drive (netboot dev kernels).
REMOTEF=""
[ "${USE_REMOTE:-1}" = 1 ] && { REMOTEF="-DUSE_REMOTE=1"; CFLAGS="$CFLAGS -DUSE_REMOTE=1"; }
[ "${REMOTE_FORCE:-0}" = 1 ] && REMOTEF="$REMOTEF -DREMOTE_FORCE_ON=1"
# Installed dashboard is the normal shell. The optional embedded fallback
# compiles the independent Dashboard project; standalone kernel needs no sibling.
DASHBOARD_UI_DIR="${PINSTANT_DASHBOARD_DIR:-../dashboard}/src/ui"
if [ "${UI2:-auto}" = auto ]; then
    UI2=0; [ -f "$DASHBOARD_UI_DIR/ui.c" ] && UI2=1
fi
if [ "$UI2" = 1 ]; then
    [ -f "$DASHBOARD_UI_DIR/ui.c" ] || { echo "UI2=1 needs PINSTANT_DASHBOARD_DIR"; exit 1; }
    CFLAGS="$CFLAGS -DUSE_UI2=1 -DPINSTANT_KERNEL_FALLBACK=1"
fi
#              # interactive GPU dashboard (agent D)
[ "${UI_STUB_DATA:-0}" = 1 ] && CFLAGS="$CFLAGS -DUI_STUB_DATA=1" # ...with mock games/store data
# HDMI audio + mixer and USB gamepads (agent F).
AVFLAGS=""
[ "${USE_AUDIO:-1}" = 1 ] && AVFLAGS="$AVFLAGS -DUSE_AUDIO=1"
[ "${USE_PADS:-1}" = 1 ] && AVFLAGS="$AVFLAGS -DUSE_PADS=1"
CFLAGS="$CFLAGS$AVFLAGS"
# USE_SMP=0 keeps the single-core fallback; 1 brings secondary cores up idle.
# Default 2 hands the foreground to core 1 (docs/smp.md).
# boot.img A/B (agent E, PLATFORM_PLAN 3a v1.9b): tryboot.img deploys + promotion to boot.img
# (boot_ramdisk). Off by default until verified on hardware; harmless on a key without boot.img.
[ "${USE_BOOTIMG:-0}" = 1 ] && CFLAGS="$CFLAGS -DUSE_BOOTIMG=1"

# pgl mini (src/kernel/mdg.h): the mini-dash drawn on the GPU, the CPU as fallback.
# MDG=0 ./build.sh: always the CPU (for A/B checks).
[ "${MDG:-1}" = 0 ] && CFLAGS="$CFLAGS -DUSE_MDG=0"

OUT="${OUT:-build}"     # OUT=build-x ./build.sh: own object dir (parallel builds); image stays in $OUT
mkdir -p "$OUT" "$OUT/libc" "$OUT/pgl"
RES="$("${CC[@]}" -print-resource-dir)/include"
KINC=(-Isrc/libc/include)
[ "$UI2" = 1 ] && KINC+=("-I$DASHBOARD_UI_DIR" -Isrc/ui)

# --- kernel ---
# HEVC decoder (rpivid) + YUV display plane, agent H. Built by default;
# USE_VDEC=0 ./build.sh leaves out src/kernel/vdec/. It runs the self-test in vdec_test.c
# at boot when sys:/test/*.rvj exists.
[ "${USE_VDEC:-1}" = 1 ] && CFLAGS="$CFLAGS -DUSE_VDEC=1"
# AAC decoder for programs (agent E, faad2; group below). USE_AAC=0 leaves it out.
[ "${USE_AAC:-1}" = 1 ] && CFLAGS="$CFLAGS -DUSE_AAC=1 -Isrc/faad2/include"
KSRC="$(ls src/kernel/*.c)"
[ "${USE_VDEC:-1}" = 1 ] && KSRC="$KSRC $(ls src/kernel/vdec/*.c)"
KSRC="$KSRC $(ls src/kernel/bt/*.c)"     # Bluetooth host stack, pure layers (agent G)
SRCS="src/boot/boot.S src/kernel/abi_stubs.S $KSRC src/font/font.c src/font/font2.c src/ui/ui_atlas.c"
OBJS=""
for f in $SRCS; do
    b=$(basename "$f"); o="$OUT/${b%.*}.o"
    # the big generated table (font2) only rebuilds when it changes
    if [ "$o" -nt "$f" ] && [ "$b" = font2.c ]; then
        OBJS="$OBJS $o"; continue
    fi
    echo "  cc  $f"
    FCFLAGS="$CFLAGS"
    # Pure drawing code only ever runs with the MMU on and only touches Normal
    # memory, where unaligned accesses are fine (mmu.c clears SCTLR.A). With
    # -mstrict-align clang spills its vector fills to the stack and stores
    # word by word, so let these use real vector stores.
    case "$b" in
        draw.c|sysui_glass.c|recovery.c|logo.c|dbg.c|glassptr.c|pointer.c|boot_anim.c)
            case "$CFLAGS" in *-DNO_MMU*) ;; *) FCFLAGS="$CFLAGS -munaligned-access" ;; esac ;;
    esac
    "${CC[@]}" $FCFLAGS "${KINC[@]}" -c "$f" -o "$o"
    OBJS="$OBJS $o"
done

# --- libc, pgl: incremental (rebuild when the source or any header of
# the group is newer than the object) ---
newest() { ls -t "$@" 2>/dev/null | head -1; }
build_group() {   # $1 = obj subdir, $2 = newest header, rest = flags ; sources in $GSRCS
    local sub=$1 hdr=$2; shift 2
    local command; command=$(printf '%s\n' "${CC[@]}" "$@")
    for f in $GSRCS; do
        local b; b=$(basename "$f"); local o="$OUT/$sub/${b%.*}.o"
        if [ "$o" -nt "$f" ] && [ "$o" -nt "$hdr" ] && [ "$o" -nt build.sh ] &&
           [ -f "$o.cmd" ] && [ "$(cat "$o.cmd")" = "$command" ]; then OBJS="$OBJS $o"; continue; fi
        echo "  cc  $f"
        rm -f "$o.cmd"
        "${CC[@]}" "$@" -c "$f" -o "$o"
        printf '%s\n' "$command" > "$o.cmd"
        OBJS="$OBJS $o"
    done
}
COMMON=(-O2 -mcpu=$CPU -fno-math-errno -nostdinc -isystem "$RES" -Isrc/libc/include $CONFIG_FLAGS ${EXTRA_CFLAGS:-} $AVFLAGS)
{ [ "${DEV:-0}" = 1 ] || [ "${WATCHDOG:-1}" = 1 ]; } && COMMON+=(-DBOOT_WATCHDOG)
GSRCS="$(ls src/libc/*.c) src/libc/setjmp.S"
build_group libc "$(newest src/libc/include/*.h)" "${COMMON[@]}" -ffreestanding -fno-builtin -Wall

# --- SD storage + game loader (agent A): FatFs, json, sha256, tar, zstd
# encoder + decoder (suspend to disk), stb_image. Always built.
mkdir -p "$OUT/storage"
GSRCS="src/fatfs/ff.c src/fatfs/ffunicode.c src/lib/json.c src/lib/sha256.c src/lib/tar.c src/lib/stb_image_impl.c src/lib/zstd.c"
build_group storage "$(newest src/fatfs/*.h src/lib/*.h src/kernel/*.h)" "${COMMON[@]}" -ffreestanding -ffunction-sections -fdata-sections -Wall -Wno-unused-function

# --- AAC decoder (agent E): faad2 2.11.4 (src/faad2, GPL-2.0-or-later, upstream
# unchanged) behind the ABI rc10 aac_* calls (src/kernel/aacdec.c). USE_AAC=0
# leaves it out (the calls answer PIN_E_NOSYS). Same flags as test/aac_host/run.sh.
# LC_ONLY_DECODER: AAC-LC plus HE-AAC v1/v2 (SBR, PS); no Main/LTP/LD/ER/960 (size).
CODECALLOC=(-include src/codec/codec_alloc_override.h)
if [ "${USE_AAC:-1}" = 1 ]; then
    mkdir -p "$OUT/faad2"
    GSRCS=""
    for f in src/faad2/libfaad/*.c; do [ "${f##*/}" = ps_dec.c ] || GSRCS="$GSRCS $f"; done
    GSRCS="$GSRCS src/codec/codec_aac_ps.c src/codec/codec_aac_state.c"
    FAADF=(-DHAVE_STDINT_H=1 -DHAVE_STRING_H=1 -DHAVE_MEMCPY=1 -DHAVE_LRINTF=1 -DLC_ONLY_DECODER '-DPACKAGE_VERSION="2.11.4"' -DAPPLY_DRC -Isrc/faad2/include -Isrc/faad2/libfaad)
    build_group faad2 "$(newest src/faad2/libfaad/*.h src/faad2/libfaad/ps_dec.c src/faad2/include/*.h src/codec/codec_aac_state.h src/codec/codec_alloc_override.h src/kernel/codec_state.h)" "${COMMON[@]}" -ffreestanding -ffunction-sections -fdata-sections "${FAADF[@]}" "${CODECALLOC[@]}" -w
fi

# --- encoded audio streams (agent H, src/kernel/audenc.c): minimp3 (CC0), dr_flac (public
# domain / MIT-0), stb_vorbis (public domain / MIT), upstream unchanged in src/codec.
mkdir -p "$OUT/codec"
GSRCS="src/codec/codecs.c src/codec/codec_vorbis.c"
build_group codec "$(newest src/codec/*.h src/codec/stb_vorbis.c)" "${COMMON[@]}" -ffreestanding -ffunction-sections -fdata-sections "${CODECALLOC[@]}" -w

# libopus1.6.1 (BSD-3-Clause): generic fixed-point, no neural/RTCD dependencies.
mkdir -p "$OUT/opus"
OPUSF=(-DOPUS_BUILD -DFIXED_POINT -DDISABLE_FLOAT_API -DVAR_ARRAYS -Isrc/opus/include -Isrc/opus/celt -Isrc/opus/silk -Isrc/opus/silk/fixed)
while IFS= read -r f; do
    f="${f%$'\r'}"
    o="$OUT/opus/${f//\//_}.o"
    if [ ! "$o" -nt "src/opus/$f" ] || [ ! "$o" -nt build.sh ]; then
        echo "  cc  src/opus/$f"
        "${CC[@]}" "${COMMON[@]}" -ffreestanding -ffunction-sections -fdata-sections "${OPUSF[@]}" -w -c "src/opus/$f" -o "$o"
    fi
    OBJS="$OBJS $o"
done < src/opus/sources.txt

# --- network (agent B): GENET glue, lwIP 2.2.1 (src/net/lwip, BSD), sockets,
# HTTP client, clock, Wi-Fi netif. Always built (sha256/tar/json/zstd come
# from the storage group).
mkdir -p "$OUT/net"
LW=src/net/lwip/src
NETF=(-ffreestanding -ffunction-sections -fdata-sections $REMOTEF -Isrc/net -I$LW/include)
GSRCS="$(ls $LW/core/*.c $LW/core/ipv4/*.c) $LW/netif/ethernet.c"
build_group net "$(newest src/net/lwipopts.h src/net/arch/cc.h)" "${COMMON[@]}" "${NETF[@]}" -w
# mbedTLS 3.6.8 (src/mbedtls, Apache-2.0 OR GPL-2.0-or-later, upstream
# unchanged) for ktls.c: HTTPS for the updater, installs and recovery.
mkdir -p "$OUT/mbedtls"
TLSF=(-Isrc/mbedtls/include -Isrc/mbedtls/kernel '-DMBEDTLS_CONFIG_FILE="mbedtls_config_kernel.h"')
GSRCS="$(ls src/mbedtls/library/*.c)"
build_group mbedtls "$(newest src/mbedtls/kernel/*.h src/libc/include/*.h)" "${COMMON[@]}" -ffreestanding -ffunction-sections -fdata-sections "${TLSF[@]}" -w
GSRCS="$(ls src/net/*.c) src/lib/http.c src/lib/clock.c"
build_group net "$(newest src/net/*.h src/lib/*.h src/kernel/*.h)" "${COMMON[@]}" "${NETF[@]}" "${TLSF[@]}" -Wall -Wno-unused-function

GSRCS="src/pgl/pgl.c src/pgl/pgl_v3d.c"
build_group pgl "$(newest src/pgl/*.h src/pgl/include/GL/*.h src/kernel/pgl_shaders.h src/kernel/v3d.h)"         "${COMMON[@]}" -Isrc/pgl/include -Isrc/kernel -Wall -Wno-unused-function

# --- optional embedded dashboard fallback from the dashboard project.
# Uses pgl and the kernel shell contract adapter.
# UI_STUB_DATA=1 swaps the real card/apps for mock data (ui_mock_shell.c).
if [ "$UI2" = 1 ]; then
    mkdir -p "$OUT/ui"
    GSRCS=""
    for f in ui.c ui_gfx.c ui_logos.c ui_qr.c ui_mock_shell.c; do GSRCS="$GSRCS $DASHBOARD_UI_DIR/$f"; done
    build_group ui "$(newest "$DASHBOARD_UI_DIR"/*.h src/ui/*.h src/pgl/include/GL/*.h)" "${COMMON[@]}" -ffreestanding -Isrc/pgl/include -Isrc/ui -Isrc/kernel -DPINSTANT_KERNEL_FALLBACK=1 -DUSE_UI2=1 -DUI_STUB_DATA=${UI_STUB_DATA:-0} -Wall -Wno-unused-function
fi

echo "  ld  kernel8.elf"
"${LD[@]}" -T link.ld $OBJS -o "$OUT/kernel8.elf"
echo "  objcopy  kernel8.img"
"${OBJCOPY[@]}" -O binary "$OUT/kernel8.elf" "$OUT/kernel8.img"

if [ "$OUT" = build ]; then
    cp "$OUT/kernel8.img" ./kernel8.img
    cp "$OUT/kernel8.elf" ./kernel8.elf
fi
echo "== done: $OUT/kernel8.img ($(wc -c < "$OUT/kernel8.img") bytes) =="
