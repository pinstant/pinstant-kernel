#!/usr/bin/env bash
# run.sh - host test of the modal-app / microapp logic that needs no kernel
# (src/kernel/guest.c, pure part): presentation, theme derivation and
# theme.json, window placement, badges. Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DGUEST_HOST -Isrc/kernel -o "$T/test_guest" test/guest_host/test_guest.c src/kernel/guest.c src/lib/json.c
"$T/test_guest"
