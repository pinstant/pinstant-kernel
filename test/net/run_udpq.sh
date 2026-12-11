#!/bin/sh
# Host test of nsock's UDP receive path (deep queues, batch receive, bursts).
#   sh test/net/run_udpq.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); L=$P/src/net/lwip/src; W=$(mktemp -d /tmp/udpq.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-label -DNET_HOST -DCLOCK_HOST \
    -I"$P/test/net" -I"$P/src/net" -I"$L/include" -o "$W/test_udpq" \
    "$P/test/net/test_udpq.c" "$P/src/net/nsock.c" "$P/src/net/net.c" "$P/src/lib/clock.c" "$P/src/lib/http.c" \
    $L/core/*.c $L/core/ipv4/*.c $L/netif/ethernet.c 2>&1 | grep -v "warning\|note:\|^ *|\|^ *[0-9]* |\|In function\|In file\|^ *from" || true
"$W/test_udpq"; R=$?; rm -rf "$W"; exit $R
