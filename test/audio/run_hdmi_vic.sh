#!/bin/sh
# Host test of src/kernel/hdmi_vic.h (AVI infoframe VIC for a forced HDMI mode).
#   sh test/audio/run_hdmi_vic.sh /path/to/project
set -e
P=$(cd "${1:-.}" && pwd); W=$(mktemp -d /tmp/hdmi_vic.XXXX)
gcc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o "$W/t" "$P/test/audio/test_hdmi_vic.c" -I"$P/src/kernel"
R=0; "$W/t" || R=1; rm -rf "$W"; exit $R
