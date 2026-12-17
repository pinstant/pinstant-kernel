#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
opts=()
main=handheld/audio-probe.c
case "${1:-stream}" in
    inspect) ;;
    stream) opts=(-DAUDIO_STREAM_TEST -I../../sdk/runtime/cart) ;;
    melody) main=handheld/speaker-test.c; opts=(-I../../sdk/runtime/cart) ;;
    tidepool|speaker)
        if [[ $1 == speaker ]]; then opts+=(-DSPEAKER_TEST); fi
        # U01 executes the embedded ARM slice with full privileges.
        # Pin the exact reviewed local release before embedding it.
        echo '4cb7ad970336398736c0154522b7db4e56f2cf9cdce6b9ddc029afd2b90eb898  ../../out/engine2/org.pinstant.tidepool-4.pcart' | sha256sum -c -
        opts+=(-DAUDIO_STREAM_TEST -DTIDEPOOL_TEST -I../../sdk/runtime/cart -mfpu=neon-vfpv4 -mfloat-abi=softfp) ;;
    *) echo "usage: $0 [inspect|stream|tidepool|melody|speaker]" >&2; exit 2 ;;
esac
PROBE_MAIN=$main bash handheld/probe.sh "${opts[@]}"
cp out/profile.pin "out/audio-${1:-stream}.pin"
