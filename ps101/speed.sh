#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
if [[ ${1:-} == --files ]]; then
    PROBE_MAIN=speed-files.c bash handheld/probe.sh -DSOFT_ONLY -DFAST_SD -Os -Iout/fat fastsd.c sd.c slot.c softsd.c out/fat/ff.c
else
    PROBE_MAIN=speed.c bash handheld/probe.sh -DSOFT_ONLY -DFAST_SD -DSPEED_TEST -O3 fastsd.c sd.c slot.c softsd.c
fi
cp out/profile.pin out/speed.pin
