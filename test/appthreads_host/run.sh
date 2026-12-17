#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
out="$work/appthreads-test"
${CC:-cc} ${CFLAGS:--O2} -std=c11 -Wall -Wextra -Werror -pthread -Isrc/kernel \
    src/kernel/appthreads.c test/appthreads_host/test_appthreads.c -o "$out"
"$out"
python3 test/appthreads_host/test_integration.py
python3 test/appthreads_host/test_kernel_edges.py
python3 test/appthreads_host/test_quiesce.py
python3 test/appthreads_host/test_loader_park.py
python3 test/appthreads_host/test_resident_shell.py
python3 test/appthreads_host/test_evict_site.py

python3 test/appthreads_host/test_display_callback.py
