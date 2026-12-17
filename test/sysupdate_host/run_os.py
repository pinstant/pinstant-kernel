#!/usr/bin/env python3
"""run_os.py - host test of OS packages in src/kernel/sysupdate.c (agent C):
the kernel goes to os/next, the root bundle (certs/cacert.pem) to
system/certs/ when newer. No store needed.

    python test/sysupdate_host/run_os.py

Builds four OS packages with the SDK's `mkbootdrive os-package` (SDK next to
this repo, or PINSTANT_SDK=path; needs the `zstandard` module or `zstd`),
then compiles test_sysupdate.c with gcc (directly on Linux, in WSL on
Windows: WSL_DISTRO, default Ubuntu) and runs `./t os <packages>`.
GPL-2.0 (this project).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from prepare import prepare

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDK = os.environ.get('PINSTANT_SDK') or os.path.join(os.path.dirname(ROOT), 'PinstantSDK')
MKB = os.path.join(SDK, 'tools', 'mkbootdrive', 'mkbootdrive.py')
CA = os.path.join(SDK, 'runtime', 'libpinhttp', 'ca', 'cacert.pem')

def bundle_with_date(dst, date_line):
    with open(CA, 'rb') as f:
        b = f.read()
    b, n = re.subn(rb'as of: [^\r\n]*', b'as of: ' + date_line.encode(), b, count=1)
    assert n == 1, 'no date line in the SDK bundle'
    with open(dst, 'wb') as f:
        f.write(b)


def main():
    if not os.path.isfile(MKB):
        sys.exit(f'run_os: SDK not found at {SDK} (set PINSTANT_SDK)')
    base = tempfile.gettempdir() if os.name != 'nt' else os.environ.get('TEMP', 'C:/Windows/Temp')
    w = tempfile.mkdtemp(prefix='pin_osupd_', dir=base)
    try:
        pk = os.path.join(w, 'pk')
        os.makedirs(pk)
        shutil.copy2(CA, os.path.join(pk, 'cacert.pem'))
        bundle_with_date(os.path.join(w, 'old.pem'), 'Mon Jun  1 04:00:00 2026 GMT')
        bundle_with_date(os.path.join(w, 'new.pem'), 'Fri Jan 15 04:00:00 2027 GMT')
        variants = {10: [], 11: ['--ca-bundle', os.path.join(w, 'old.pem')], 12: ['--no-ca-bundle'],
                    13: ['--ca-bundle', os.path.join(w, 'new.pem')]}
        for v, extra in variants.items():
            dist = os.path.join(w, f'dist{v}')
            # a kernel carries the version it was built as (build.sh, 7.1.1);
            # os-package checks it against --version / --version-name
            kern = os.path.join(w, f'kernel8-{v}.img')
            with open(kern, 'wb') as f:
                f.write(os.urandom(65536) + b'PINSTANT-OS-BUILT:%d os.%d\x00' % (v, v))
            r = subprocess.run([sys.executable, MKB, 'os-package', os.path.join(w, f'st{v}'), '--kernel', kern,
                                '--version', str(v), '--abi', '1.0', '--art', os.path.join(w, 'art'),
                                '--dist', dist] + extra, capture_output=True, text=True)
            if r.returncode:
                sys.exit(f'run_os: os-package {v} failed:\n{r.stdout}{r.stderr}')
            pkgs = [n for n in os.listdir(dist) if n.endswith('.tar.zst')]
            shutil.copy2(os.path.join(dist, pkgs[0]), os.path.join(pk, f'os-{v}.tar.zst'))
        prepare(Path(w))
        sh = 'bash test/sysupdate_host/build_host.sh && ./t os pk'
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
