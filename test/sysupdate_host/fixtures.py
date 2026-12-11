#!/usr/bin/env python3
"""Fetch public fixtures with system TLS verification and hash checks."""
import hashlib
import json
from pathlib import Path
import sys
import urllib.parse
import urllib.request
store = sys.argv[1].rstrip('/')
def request(path):
    url = urllib.parse.urljoin(store + '/', path)
    req = urllib.request.Request(url, headers={'X-Pinstant-ABI': '1.0'})
    with urllib.request.urlopen(req, timeout=30) as response:
        return response.read()
def metadata(version):
    return json.loads(request('/api/v1/system/updates?' + urllib.parse.urlencode({
        'shell': f'org.pinstant.dashboard:{version}', 'channel': 'dev'})))['shell']
def download(full, output):
    payload = request(full['url'])
    assert len(payload) == full['size'], 'fixture size mismatch'
    digest = hashlib.sha256(payload).hexdigest()
    assert digest == full['sha256'], 'fixture SHA256 mismatch'
    Path(output).write_bytes(payload)
    print(f'fixture {output}: version {full["version"]}, {len(payload)} bytes, sha256 {digest}')
latest = metadata(0)['latest']
download(latest['full'], 'pkg.tar.zst')
# Use an actual served delta base, rather than assuming contiguous versions.
old_version = 0
for version in range(int(latest['version']) - 1, max(0, int(latest['version']) - 17), -1):
    offered = metadata(version)
    if not offered.get('deltas'):
        continue
    current = metadata(0)
    assert current['latest']['version'] == latest['version'], 'feed changed; rerun'
    path = f'/files/packages/org.pinstant.dashboard/org.pinstant.dashboard-{version}.tar.zst'
    payload = request(path)
    Path('old.tar.zst').write_bytes(payload)
    old_version = version
    print(f'delta base version {version}: {len(payload)} bytes, sha256 {hashlib.sha256(payload).hexdigest()}')
    break
Path('old-version.txt').write_text(str(old_version))
if not old_version:
    print('SKIP live delta: public feed offers no delta from the last16versions; full install/unpack still run')
