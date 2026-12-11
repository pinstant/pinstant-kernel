#!/usr/bin/env bash
# run.sh - host test of the screensaver logic that needs no kernel
# (src/kernel/scrsave.c, pure part): config parsing, what counts as input,
# the random pick. Needs a host C compiler (CC=clang on Windows).
set -euo pipefail
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
${CC:-cc} -O1 -g -Wall -DSCRSAVE_HOST -Isrc/kernel -o "$T/test_scrsave" test/scrsave_host/test_scrsave.c src/kernel/scrsave.c src/lib/json.c
"$T/test_scrsave"

# The background tick (agent D): scrsave.c's kernel part with a fake loader
# on ucontext (Linux / WSL). The kernel headers are copied with a host
# kernel.h (the clock reads host_us instead of cntpct_el0).
K="$T/k"
mkdir -p "$K/kernel" "$K/fatfs" "$K/net" "$K/lib"
cp src/kernel/*.h src/kernel/scrsave.c "$K/kernel/"
cp src/fatfs/*.h "$K/fatfs/"; cp src/net/*.h "$K/net/"; cp src/lib/json.h "$K/lib/"
python3 - "$K/kernel/kernel.h" <<'PY'
import re, sys
p = sys.argv[1]; s = open(p).read()
s = re.sub(r'static inline uint64_t read_cntpct\(void\) \{.*?\n\}\nstatic inline uint32_t read_cntfrq\(void\) \{.*?\n\}\n',
           'extern uint64_t host_us;\nstatic inline uint64_t read_cntpct(void) { return host_us; }\n'
           'static inline uint32_t read_cntfrq(void) { return 1000000u; }\n', s, count=1, flags=re.S)
assert 'host_us' in s
open(p, 'w').write(s)
PY
${CC:-cc} -O1 -g -Wall -Wno-unused-function -DUSE_AUDIO=1 -I"$K/kernel" -o "$T/test_bgtick" \
    test/scrsave_host/test_bgtick.c "$K/kernel/scrsave.c" src/lib/json.c
"$T/test_bgtick"
