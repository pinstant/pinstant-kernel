#!/usr/bin/env bash
# Verified public HTTPS; real FatFs RAM disk/update/unpack paths.
set -euo pipefail
SRC="${SRC:-$(cd "$(dirname "$0")/../.." && pwd)}"
STORE="${1:-https://pinstant.ezmuze.co.uk}"
# W, when supplied, is only a parent. Never erase a caller-provided directory.
PARENT="${W:-${TMPDIR:-/tmp}}"
mkdir -p "$PARENT"
WORK=$(mktemp -d "$PARENT/pin_sysupdate_XXXXXXXX")
trap 'rm -rf -- "$WORK"' EXIT
python3 "$SRC/test/sysupdate_host/prepare.py" "$WORK"
cd "$WORK"
bash test/sysupdate_host/build_host.sh
python3 test/sysupdate_host/test_transport.py
./t probe "${STORE%/}/api/v1/store"
python3 test/sysupdate_host/fixtures.py "$STORE"
OLDV=$(cat old-version.txt)
if [ "$OLDV" -gt 0 ]; then
    ./t "$STORE" pkg.tar.zst old.tar.zst "$OLDV"
else
    ./t "$STORE" pkg.tar.zst
fi
