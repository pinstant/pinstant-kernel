#!/usr/bin/env bash
# run.sh - host test of the app watcher's rules (src/kernel/watch.c, pure
# part): when a program counts as hung, and whether the player is asked.
# Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DWATCH_HOST -Isrc/kernel -o "$T/test_watch" test/watch_host/test_watch.c src/kernel/watch.c
"$T/test_watch"
