"""Stage a Pi 400 engine and dashboard content packages for signed cartridges."""
from pathlib import Path
import json,shutil,sys,subprocess as sp,tempfile,os
here=Path(__file__).resolve().parent
root=here.parents[2]
sdk=root/'sdk'
cart=here.parent
work=tempfile.TemporaryDirectory()
out=Path(work.name)
releases=Path(os.environ.get('PIN_CART_OUTPUT',root/'out/engine2/store'))
releases.mkdir(parents=True,exist_ok=True)
pin=[sys.executable,'-B',str(sdk/'tools/pin.py')]
engine=out/'engine'
src=engine/'src'
src.mkdir(parents=True,exist_ok=True)
def package(folder,manifest,build):
    project=dict(sdk_min='1.0.0-rc15',sdk='1.0.0',manifest=manifest,build=build)
    (folder/'pin.json').write_text(json.dumps(project,indent=2))
    sp.run(pin+['art',str(folder)],check=True)
    sp.run(pin+['package',str(folder)],check=True)
    for pkg in (folder/'dist').rglob('*'):
        if pkg.is_file():shutil.copyfile(pkg,releases/pkg.name)

for file in [here/'player.c',here/'full.h',here/'v3d.c',cart/'shelf.c',cart/'shelf.h',cart/'graphics.h',
             *[sdk/'runtime/cart'/h for h in ('dual.h','native.h')],
             sdk/'runtime/pgl/pgl_backend.h',cart/'../src/lib/sha256.h',cart/'../src/lib/sha256.c']:
    shutil.copyfile(file,src/file.name)
(src/'verify.h').write_text((cart/'verify.h').read_text().replace('../src/lib/sha256.h','sha256.h'))
sp.run(pin+['cart','public',str(src/'cart-key.inc')],check=True)
common=dict(creator=dict(id='pinstant',name='Pinstant'),license='GPL-2.0-or-later',
            age_rating=dict(system='PEGI',value=3),links=[],media={})
udp=os.getenv('PIN_CART_UDP')=='1'
source_url=os.environ.get('PIN_CART_SOURCE_URL')
links=[dict(type='source',url=source_url)] if source_url else []
package(engine,dict(common,id='org.pinstant.engine.native',type='engine',title='Pinstant Native',
    version=8,version_name='2.2.0',category='Engines',description='Run signed Pinstant cartridges on Pi 400 with V3D.',
    links=links,permissions=['net'] if udp else [],
    provides=[dict(format='pinstant',name='Pinstant',extensions=['.pcart'],format_api=4)]),
    dict(sources=['src/*.c'],include=['src'],libs=['pgl'],defines=['PIN_CART_PLAYER']+(['PIN_CART_UDP'] if udp else []),
         cflags=['-O2'],stack_size=1048576,data=[]))
for arg in sys.argv[1:]:
    sp.run(pin+['cart','package',arg,releases,'--creator','pinstant','--license','MIT','--pegi','3'],check=True)
