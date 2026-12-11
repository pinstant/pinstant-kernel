#!/bin/sh
# Host test of the console network stack (lwIP + src/net + src/lib) on Linux.
# Needs root (creates a TAP device), gcc, python3 and a zstd CLI.
#   sudo sh test/net/run.sh /path/to/project [path/to/zstd]
set -e
P=$(cd "$1" && pwd); ZSTD=${2:-zstd}
W=$(mktemp -d /tmp/nettest.XXXX); cd "$W"
L=$P/src/net/lwip/src
LW="$L/core/*.c $L/core/ipv4/*.c $L/netif/ethernet.c"
gcc -O2 -g -Wall -Wno-unused-function -DNET_HOST -DCLOCK_HOST \
    -I"$P/test/net" -I"$P/src/net" -I"$L/include" -o test_http \
    "$P/test/net/test_http.c" "$P/test/net/tapdev.c" "$P/src/net/net.c" "$P/src/net/nsock.c" "$P/src/lib/http.c" \
    "$P/src/lib/clock.c" "$P/src/lib/tar.c" "$P/src/lib/sha256.c" "$P/src/lib/zstddeclib.c" $LW
# test data: a small package and a --patch-from delta with a > 8 MB window
mkdir -p pkg/media
head -c 3000000 /dev/urandom > pkg/game.elf
python3 -c "print('{\"id\":\"t\"}')" > pkg/manifest.json
head -c 123457 /dev/urandom > pkg/media/icon.png
(cd pkg && sha256sum game.elf manifest.json media/icon.png) > pkg.sums
tar -C pkg -cf pkg.tar . && "$ZSTD" -q -19 pkg.tar -o pkg.tar.zst
head -c 20000000 /dev/urandom > old.bin
python3 - <<'PY'
d = bytearray(open("old.bin","rb").read())
d[5000000:5000100] = b"x" * 100; d += b"tail" * 1000; d = d[:9000000] + d[9500000:]
open("new.bin","wb").write(d)
PY
sha256sum new.bin | cut -d' ' -f1 > new.sum
"$ZSTD" -q --patch-from=old.bin new.bin -o patch.zst
ip tuntap del pitap0 mode tap 2>/dev/null || true
./test_http & TP=$!
sleep 0.3
ip addr add 10.0.0.1/24 dev pitap0; ip link set pitap0 up
QUIET=1 python3 "$P/test/net/server.py" 8000 "$W" & SP=$!
sleep 1
wait $TP; R=$?
kill $SP; rm -rf "$W"
exit $R
