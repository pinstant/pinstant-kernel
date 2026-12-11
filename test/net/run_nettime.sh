#!/bin/sh
# Host test of nettime.c (SNTP wall clock) + sntp_proto.h (no TAP, no root).
#   sh test/net/run_nettime.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); L=$P/src/net/lwip/src; W=$(mktemp -d /tmp/nettime.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-label -DNET_HOST -DCLOCK_HOST \
    -I"$P/test/net" -I"$P/src/net" -I"$L/include" -o "$W/test_nettime" \
    "$P/test/net/test_nettime.c" "$P/src/net/nettime.c" "$P/src/net/net.c" "$P/src/lib/clock.c" "$P/src/lib/http.c" \
    $L/core/*.c $L/core/ipv4/*.c $L/netif/ethernet.c 2>&1 | grep -v "warning\|note:\|^ *|\|^ *[0-9]* |\|In function\|In file\|^ *from" || true
R=0; "$W/test_nettime" || R=1; "$W/test_nettime" failover || R=1; rm -rf "$W"; exit $R
