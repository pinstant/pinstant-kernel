#!/usr/bin/env bash
# run.sh - host test of the foreground lock (fg.c) with two threads as the
# game's core and the dashboard's core, and of the system-call stubs: every
# slot of the table has one, and the generated files are up to date.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 tools/gen_abi_stubs.py --check
python3 test/fg_host/test_stubs.py
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
LIBS=""
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ;; *) LIBS="-lpthread" ;; esac
${CC:-cc} -O2 -g -Wall -Wextra -Werror -DHOST -DSPIN_CHECK -Isrc/kernel -o "$T/test_fg" test/fg_host/test_fg.c \
    src/kernel/spin.c src/kernel/fg.c $LIBS
"$T/test_fg"
