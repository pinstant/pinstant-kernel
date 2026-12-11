#!/bin/sh
# Host tests for the Bluetooth host stack (src/kernel/bt). From the repo root:
#   sh test/bt_host/run.sh
set -e
out=${TMPDIR:-/tmp}/bt_host.$$
mkdir -p "$out"
B=src/kernel/bt
CC="cc -g -Wall -Wextra -Werror -fsanitize=address,undefined -I$B"
$CC -o "$out/h4"    test/bt_host/test_bt_h4.c    $B/bt_h4.c
$CC -o "$out/hcd"   test/bt_host/test_bt_hcd.c   $B/bt_hcd.c
$CC -o "$out/hci"   test/bt_host/test_bt_hci.c   $B/bt_hci.c $B/bt_h4.c
$CC -o "$out/l2cap" test/bt_host/test_bt_l2cap.c $B/bt_l2cap.c
$CC -o "$out/sdp"   test/bt_host/test_bt_sdp.c   $B/bt_sdp.c
$CC -o "$out/pads"  test/bt_host/test_bt_pads.c  $B/bt_pads.c
$CC -o "$out/store" test/bt_host/test_bt_store.c $B/bt_store.c src/lib/json.c
$CC -o "$out/host"  test/bt_host/test_bt_host.c  $B/bt_host.c $B/bt_le.c $B/bt_aes.c $B/bt_hci.c $B/bt_h4.c $B/bt_l2cap.c $B/bt_sdp.c
$CC -o "$out/le"    test/bt_host/test_bt_le.c    $B/bt_host.c $B/bt_le.c $B/bt_aes.c $B/bt_hci.c $B/bt_h4.c $B/bt_l2cap.c $B/bt_sdp.c
for t in h4 hcd hci l2cap sdp pads store host le; do echo "== $t"; "$out/$t"; done
rm -rf "$out"
