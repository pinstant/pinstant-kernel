#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p build
cc=${CC:-cc}
"$cc" -g -O1 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -DHOST -DGUEST_HOST -Isrc/kernel ${CFLAGS:-} \
 test/native_ui_text_test.c src/kernel/native_ui_text.c src/kernel/sysui.c src/kernel/sysui_glass.c src/kernel/sysui_wifi.c src/kernel/sysui_osk.c src/kernel/sysui_devices.c \
 src/kernel/sysui_draw.c src/kernel/sysui_font.c src/kernel/sysui_media.c src/kernel/sysui_settings.c src/kernel/sysui_glyph.c src/kernel/pin_hints.c src/kernel/sysui_power.c src/kernel/sysui_engset.c src/kernel/engset.c src/kernel/os_settings.c src/kernel/media.c src/kernel/guest.c src/kernel/inputdev.c src/kernel/keylayout.c \
 src/lib/json.c src/ui/ui_atlas.c -lm -o build/native_ui_text_test
./build/native_ui_text_test
