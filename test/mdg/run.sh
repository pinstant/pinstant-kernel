#!/bin/sh
# run.sh - pgl mini (src/kernel/mdg.c) host test: every mini-dash primitive
# drawn by the CPU and through the GPU path (test/mdg/mdg_soft.c, the
# reference of what mdg_v3d.c hands the V3D) must match; fallbacks and
# batching. Writes build/mdg_*.ppm. Needs a host C compiler.
set -eu
cd "$(dirname "$0")/../.."
mkdir -p build
"${CC:-cc}" -O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-missing-field-initializers -DHOST -DGUEST_HOST \
 -fsanitize=address,undefined -Isrc/kernel ${CFLAGS:-} \
 test/mdg/test_mdg.c test/mdg/mdg_soft.c src/kernel/mdg.c src/kernel/sysui_draw.c src/kernel/sysui_font.c \
 src/kernel/sysui_glass.c src/kernel/guest.c src/lib/json.c src/ui/ui_atlas.c -lm -o build/mdg_test
./build/mdg_test
