#!/bin/sh
# Host tests of src/lib/perfgov.h + the perf block in src/lib/bootcfg.h.
#   sh test/perf_gov_host/run.sh [/path/to/project]
set -e
P=$(cd "${1:-.}" && pwd); W=$(mktemp -d)
gcc -O1 -g -Wall -Wextra ${SAN--fsanitize=address,undefined} -o "$W/t" "$P/test/perf_gov_host/test_perf_gov.c" "$P/src/lib/json.c" -I"$P/src/lib"
R=0; "$W/t" || R=1; rm -rf "$W"; exit $R
