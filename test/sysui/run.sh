#!/bin/sh
# run.sh - the mini-dash host test (test/sysui_test.c): pages, keys, actions,
# the opening-press guard; writes build/sysui_*.ppm. Needs a host C compiler.
set -eu
cd "$(dirname "$0")/../.."
mkdir -p build
"${CC:-cc}" -O1 -g -Wall -Wno-format-truncation -DHOST -DGUEST_HOST -Isrc/kernel ${CFLAGS:-} \
 test/sysui_test.c src/kernel/sysui.c src/kernel/sysui_glass.c src/kernel/sysui_wifi.c src/kernel/sysui_osk.c src/kernel/sysui_devices.c \
 src/kernel/sysui_settings.c src/kernel/os_settings.c src/kernel/sysui_draw.c src/kernel/sysui_glyph.c src/kernel/pin_hints.c \
 src/kernel/sysui_power.c src/kernel/sysui_engset.c src/kernel/engset.c src/kernel/sysui_font.c src/kernel/sysui_media.c src/kernel/media.c src/kernel/guest.c \
 src/kernel/inputdev.c src/kernel/keylayout.c src/lib/json.c src/ui/ui_atlas.c -lm -o build/sysui_test
./build/sysui_test
# pgl mini: the same shots drawn through the GPU path must match (mdg.h).
"${CC:-cc}" -O1 -g -Wall -Wno-format-truncation -DHOST -DGUEST_HOST -DMDG_PARITY -Isrc/kernel ${CFLAGS:-} \
 test/sysui_test.c src/kernel/sysui.c src/kernel/sysui_wifi.c src/kernel/sysui_osk.c src/kernel/sysui_devices.c \
 src/kernel/sysui_settings.c src/kernel/os_settings.c src/kernel/sysui_draw.c src/kernel/sysui_glyph.c src/kernel/pin_hints.c \
 src/kernel/sysui_power.c src/kernel/sysui_engset.c src/kernel/engset.c src/kernel/sysui_font.c src/kernel/sysui_media.c src/kernel/media.c src/kernel/guest.c \
 src/kernel/inputdev.c src/kernel/keylayout.c src/lib/json.c src/ui/ui_atlas.c src/kernel/sysui_glass.c src/kernel/mdg.c test/mdg/mdg_soft.c -lm -o build/sysui_gpu_test
./build/sysui_gpu_test | grep -v "^  wrote"
