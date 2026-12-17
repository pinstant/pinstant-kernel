#!/usr/bin/env bash
# run.sh - host test of the pure part of src/kernel/liverun.c (a game that
# keeps running under the dashboard): the slice budget, the pacing gate that
# keeps a commit from tearing, the render size suggested for a card and the
# half-rate rule for games that ignore it. Needs a host C compiler.
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -Wextra -DLIVERUN_HOST -Isrc/kernel -o "$T/test_liverun" test/liverun_host/test_liverun.c src/kernel/liverun.c
"$T/test_liverun"
