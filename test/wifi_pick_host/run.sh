#!/bin/sh
# Host tests for src/kernel/wifi_pick.c. From the repo root: sh test/wifi_pick_host/run.sh
set -e
out=${TMPDIR:-/tmp}/wifi_pick_host.$$
mkdir -p "$out"
cc -O1 -g -Wall -Wextra -Werror -Isrc/kernel -fsanitize=address,undefined -o "$out/t" \
   test/wifi_pick_host/test_wifi_pick.c src/kernel/wifi_pick.c
"$out/t"
rm -rf "$out"
