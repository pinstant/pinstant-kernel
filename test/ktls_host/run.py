#!/usr/bin/env python3
"""Host tests for the kernel's HTTPS transport (src/net/ktls.c).

    python test/ktls_host/run.py            # local tests (TEST-ONLY certificates)
    python test/ktls_host/run.py live URL   # also fetch real servers (built-in roots)

Copies src/net/ktls.[ch], src/lib/http.[ch] + clock + sha256, src/mbedtls
(the kernel's configuration) and the SDK's tests/host/https server + test
certificates into a temporary folder, builds test_ktls.c with gcc in WSL
(Ubuntu; plain bash elsewhere) with ASan/UBSan, starts the server on free
local ports and runs the tests.
SPDX-License-Identifier: GPL-2.0-or-later
"""
import os, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDK = os.environ.get('PINSTANT_SDK') or os.path.join(os.path.dirname(ROOT), 'PinstantSDK')
HTTPS = os.path.join(SDK, 'tests', 'host', 'https')


def copy_lf(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(src, 'rb') as f:
        b = f.read()
    if not src.endswith(('.pem', '.key')):
        b = b.replace(b'\r\n', b'\n')
    with open(dst, 'wb') as f:
        f.write(b)


def copy_tree(src, dst):
    for dp, _, fs in os.walk(src):
        for f in fs:
            s = os.path.join(dp, f)
            copy_lf(s, os.path.join(dst, os.path.relpath(s, src)))


GO = r"""set -e
TLS='-Isrc/mbedtls/include -Isrc/mbedtls/kernel -DMBEDTLS_CONFIG_FILE="mbedtls_config_kernel.h"'
mkdir -p o
for f in src/mbedtls/library/*.c; do
    gcc -O2 -w $TLS -c "$f" -o "o/$(basename "$f" .c).o" &
    if [ "$(jobs -r | wc -l)" -ge 16 ]; then wait -n; fi
done
wait
gcc -O1 -g -Wall -Wno-unused-function -DKTLS_HOST -DCLOCK_HOST -DTIME_WAIT_MS=500 -DRNG_WAIT_MS=1000 $TLS     -fsanitize=address,undefined -o t test/ktls_host/test_ktls.c src/net/ktls.c src/lib/http.c     src/lib/clock.c src/lib/sha256.c o/*.o
PORT=$((40000 + RANDOM % 20000))
python3 srv/server.py $PORT < <(sleep 900) > srv.out &
SRV=$!
for i in $(seq 50); do grep -q ready srv.out 2>/dev/null && break; sleep 0.1; done
set +e
./t $PORT srv/certs
R=$?
@LIVE@
kill $SRV
exit $R
"""


def main():
    if not os.path.isdir(HTTPS):
        sys.exit(f'run: SDK test server not found at {HTTPS} (set PINSTANT_SDK)')
    base = os.environ.get('TEMP', 'C:/Windows/Temp') if os.name == 'nt' else tempfile.gettempdir()
    w = tempfile.mkdtemp(prefix='pin_ktls_', dir=base)
    try:
        for n in ('ktls.c', 'ktls.h', 'ktls_roots.h', 'nsock.h'):
            copy_lf(os.path.join(ROOT, 'src', 'net', n), os.path.join(w, 'src', 'net', n))
        for n in ('http.c', 'http.h', 'clock.c', 'clock.h', 'sha256.c', 'sha256.h'):
            copy_lf(os.path.join(ROOT, 'src', 'lib', n), os.path.join(w, 'src', 'lib', n))
        for d in ('library', 'include', 'kernel'):
            copy_tree(os.path.join(ROOT, 'src', 'mbedtls', d), os.path.join(w, 'src', 'mbedtls', d))
        copy_lf(os.path.join(ROOT, 'test', 'ktls_host', 'test_ktls.c'), os.path.join(w, 'test', 'ktls_host', 'test_ktls.c'))
        copy_lf(os.path.join(HTTPS, 'server.py'), os.path.join(w, 'srv', 'server.py'))
        copy_tree(os.path.join(HTTPS, 'certs'), os.path.join(w, 'srv', 'certs'))
        live = ''
        if len(sys.argv) > 2 and sys.argv[1] == 'live':
            live = './t live ' + ' '.join("'" + u + "'" for u in sys.argv[2:]) + ' || R=1'
        with open(os.path.join(w, 'go.sh'), 'w', newline='\n') as f:
            f.write(GO.replace('@LIVE@', live))
        sh = 'bash go.sh'
        if os.name == 'nt':
            d = os.path.abspath(w)
            wd = '/mnt/' + d[0].lower() + d[2:].replace('\\', '/')
            cmd = ['wsl', '-d', os.environ.get('WSL_DISTRO', 'Ubuntu'), '-e', 'bash', '-c', f'cd "{wd}" && {sh}']
        else:
            cmd = ['bash', '-c', sh]
        return subprocess.run(cmd, cwd=w).returncode
    finally:
        shutil.rmtree(w, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
