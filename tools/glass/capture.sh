#!/usr/bin/env bash
# Use the SDK's Mesa reference build and capture utility (see tools/shaders/fx).
set -euo pipefail
cd "$(dirname "$0")"
fx=${PINSTANT_SDK:-../../../sdk}/tools/shaders/fx
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp -r "$fx/shaders" "$tmp/"
cp reduce.frag finish.frag layer.frag preview.frag plane.frag corner.frag "$tmp/shaders/"
sed -e 's/Binding b\[2\]/Binding b[3]/' -e 's/bindingCount = 2/bindingCount = 3/' \
    -e '/{ 1, VK_DESCRIPTOR_TYPE_COMBINED/i\        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },' \
    "$fx/fx_capture.c" > "$tmp/fx_capture.c"
sed 's/PROGS=".*"/PROGS="check_tex reduce blur_down finish layer preview plane corner"/' "$fx/run_capture.sh" > "$tmp/run_capture.sh"
bash "$tmp/run_capture.sh"
python3 generate.py "$fx" "$tmp/dump/fx_mesa_dump.txt"
