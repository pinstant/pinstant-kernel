#!/bin/sh
# Host tests for src/kernel/wifi_store.c. From the repo root: sh test/wifi_store_host/run.sh
set -e
out=${TMPDIR:-/tmp}/wifi_store_host.$$
mkdir -p "$out"
cc -O1 -g -Wall -Wextra -Werror -DWIFI_STORE_HOST -Itest/wifi_store_host -Isrc/kernel \
   -fsanitize=address,undefined -o "$out/t" \
   test/wifi_store_host/test_wifi_store.c src/kernel/wifi_store.c src/kernel/wifi_crypto.c src/lib/json.c
"$out/t" "$out"
rm -rf "$out"
