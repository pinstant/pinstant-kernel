#!/bin/sh
# Host test of net.c's Wi-Fi hooks + remote_secret.h (no TAP, no root).
#   sh test/net/run_wifi_hooks.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); L=$P/src/net/lwip/src; W=$(mktemp -d /tmp/wifih.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-label -DNET_HOST -DCLOCK_HOST \
    -I"$P/test/net" -I"$P/src/net" -I"$L/include" -o "$W/test_wifi_hooks" \
    "$P/test/net/test_wifi_hooks.c" "$P/src/net/net.c" "$P/src/lib/clock.c" \
    $L/core/*.c $L/core/ipv4/*.c $L/netif/ethernet.c 2>&1 | grep -v "warning\|note:\|^ *|\|^ *[0-9]* |\|In function\|In file\|^ *from" || true
"$W/test_wifi_hooks"; R=$?; rm -rf "$W"; exit $R
