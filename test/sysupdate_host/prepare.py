#!/usr/bin/env python3
"""Copy current updater sources/includes into a caller-owned temporary tree."""
from pathlib import Path
import sys
ROOT = Path(__file__).resolve().parents[2]
KERNEL = 'blkq.c storage.c sdpart.c games.c sysupdate.c'.split()
LIB = 'json.c sha256.c tar.c zstddeclib.c stb_image_impl.c http.c clock.c'.split()
def copy_lf(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(source.read_bytes().replace(b'\r\n', b'\n'))
def prepare(destination):
    destination = Path(destination)
    for directory, sources in (('kernel', KERNEL), ('lib', LIB)):
        origin = ROOT / 'src' / directory
        # Include additions cannot stale a hand-maintained header copy list.
        for path in [*origin.glob('*.h'), *(origin / name for name in sources)]:
            copy_lf(path, destination / 'src' / directory / path.name)
    for directory in ('fatfs', 'mbedtls/include', 'mbedtls/library', 'mbedtls/kernel'):
        origin = ROOT / 'src' / directory
        for path in origin.rglob('*'):
            if path.is_file():
                copy_lf(path, destination / 'src' / directory / path.relative_to(origin))
    for name in ('ktls.c', 'ktls.h', 'ktls_roots.h', 'nsock.h'):
        copy_lf(ROOT / 'src/net' / name, destination / 'src/net' / name)
    origin = ROOT / 'test/sysupdate_host'
    for name in ('test_sysupdate.c', 'host_transport.c', 'build_host.sh', 'fixtures.py', 'test_transport.py'):
        copy_lf(origin / name, destination / 'test/sysupdate_host' / name)
if __name__ == '__main__':
    prepare(sys.argv[1])
