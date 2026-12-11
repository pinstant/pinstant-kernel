#!/bin/sh
# Host test of the remote tools receive queue (src/net/rxq.h) with lwIP's pbufs.
#   sh test/net/run_rxq.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); L=$P/src/net/lwip/src; W=$(mktemp -d /tmp/rxq.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wno-unused-function -DNET_HOST -I"$P/test/net" -I"$P/src/net" -I"$L/include" \
    "$P/test/net/test_rxq.c" "$L/core/pbuf.c" "$L/core/mem.c" "$L/core/memp.c" "$L/core/def.c" \
    "$L/core/stats.c" -o "$W/test_rxq"
"$W/test_rxq"; R=$?; rm -rf "$W"; exit $R
