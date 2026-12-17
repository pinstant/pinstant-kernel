"""Prepare a local PS101 test cart from verified public Store downloads."""
import argparse
import sys
import hashlib
import json
from pathlib import Path
import tarfile
import urllib.request

import zstandard

BASE='https://pinstant.ezmuze.co.uk'
OUT=Path(__file__).resolve().parent/'out'
sys.path.insert(0, str(OUT.parents[2]/'sdk/ports/quake'))
import package_engine
PROVIDER=package_engine.provider
GAME='com.idsoftware.quake'
RELEASES={
    GAME:(8,'73aa5c81a78dd2136a21676b1d9e017e9692e1ae117be0caf770bc40f99c3402')
}


def read_release(name):
    version,digest=RELEASES[name]
    path=OUT/(name+'.tar.zst')
    if not path.exists():
        with urllib.request.urlopen(BASE+'/api/v1/games/'+name+'/update?from=0',timeout=20) as f:
            plan=json.load(f)['full']
        if (plan['version'],plan['sha256'])!=(version,digest) or not plan['url'].startswith('/files/packages/'):
            raise ValueError('Store version changed. Review the release before using it.')
        with urllib.request.urlopen(BASE+plan['url'],timeout=60) as f:
            blob=f.read(16000000)
        if hashlib.sha256(blob).hexdigest()!=digest:
            raise ValueError('Bad Store checksum')
        path.write_bytes(blob)
    if hashlib.sha256(path.read_bytes()).hexdigest()!=digest:
        raise ValueError('Bad cached package '+name)
    manifest=pak=None
    with path.open('rb') as fp, zstandard.ZstdDecompressor().stream_reader(fp) as stream, \
            tarfile.open(fileobj=stream,mode='r|') as tar:
        for entry in tar:
            if not entry.isfile():continue
            if entry.name=='manifest.json':
                manifest=json.load(tar.extractfile(entry))
            if name==GAME and entry.name=='id1/pak0.pak':
                pak=tar.extractfile(entry).read()
    if not manifest or manifest['id']!=name or manifest['version']!=version:
        raise ValueError('Unexpected Store manifest')
    return manifest,pak


def prepare(root):
    OUT.mkdir(exist_ok=True)
    engine,_=package_engine.read_provider(package_engine.package)
    game,pak=read_release(GAME)
    if engine['type']!='engine' or not any(
            p['format']=='quake-pak' and p['format_api']==1 for p in engine['provides']):
        raise ValueError('Missing quake-pak API 1 provider')
    if not pak or hashlib.md5(pak).hexdigest()!='5906e5998fc3d896ddaf5e6a62e03abb':
        raise ValueError('Unexpected game data')
    if not root.is_dir():raise ValueError('Choose an existing folder')
    dest=root/'PAK0.PAK'
    if dest.exists():
        if dest.read_bytes()!=pak:raise FileExistsError('Refusing to replace another PAK')
    else:
        with dest.open('xb') as f:f.write(pak)
    # Version 8 is a combined Pi release. This descriptor is a local conversion.
    cart=dict(id=game['id'],version=game['version'],type='game',
              requires=dict(format='quake-pak',format_api=1),content=['id1/pak0.pak'])
    (OUT/'cart.json').write_text(json.dumps(cart,indent=2))
    print(PROVIDER,engine['version'],'+ local cart from',game['id'],game['version'],dest)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--to',type=Path,default=OUT)
    prepare(parser.parse_args().to)
