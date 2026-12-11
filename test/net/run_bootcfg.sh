#!/bin/sh
# Host test of src/lib/bootcfg.h (config.txt hdmi_*:1 repair).
#   sh test/net/run_bootcfg.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); W=$(mktemp -d /tmp/bootcfg.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o "$W/t" "$P/test/net/test_bootcfg.c" -I"$P/src/lib"
R=0; "$W/t" || R=1; rm -rf "$W"; exit $R
