"""Exercise persistent signed cartridges on a disposable UEFI USB disk."""
import hashlib
import struct
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/'kernel/uefi'))
from smoke_lan import boot, ADDR, pc64

def ready():
    for _ in range(60):
        time.sleep(.7)
        try:
            if pc64.exchange(ADDR,key,timeout=3)['ready']:return
        except (OSError,ConnectionError):
            pass
    raise RuntimeError('UEFI network timeout')

def request(payload,expected=None):
    result=pc64.exchange(ADDR,key,pc64.CART_COMMAND,payload,timeout=10)
    if expected is not None:assert result==expected,(result,expected)
    return result

def game(name='org.pinstant.tidepool',pgl=False,keyboard=None):
    request(b'+'+name.encode(),'STARTING')
    for _ in range(20):
        time.sleep(.25)
        if request(b'active')==name and int(request(b'frames'))>2:break
    else:raise RuntimeError('no game frames')
    if pgl:
        report=request(b'pgl').split()
        assert report[:2]==['PGL','CPU'] and int(report[2])>=2 and report[3:]==['err','0'],report
    if keyboard:
        keyboard.write(b'sendkey ret\n')
        keyboard.flush()
        time.sleep(1.5)
    request(b'home','HOME')
    time.sleep(.5)
    request(b'active','-')

with tempfile.TemporaryDirectory() as d:
    disk=Path(d)/'usb.img'
    with disk.open('wb') as f:f.truncate(128<<20)
    subprocess.run(['mkfs.fat','-F','32',disk],check=True)
    subprocess.run(['mcopy','-s','-i',disk,root/'native/uefi/EFI','::/'],check=True)
    key=os.urandom(32)
    subprocess.run(['mcopy','-o','-i',disk,'-','::/EFI/PINSTANT/LAN.KEY'],input=key,check=True)
    data=(root/'out/signed/tidepool.pcart').read_bytes()
    with boot(disk):
        ready()
        request(b'list0','-')
        for i in (59,512,len(data)-1):
            request(data[:i]+bytes([data[i]^1])+data[i+1:],'BAD_CART')
        request(data[:-1],'BAD_CART')
        request(data,'INSTALLED')
        request(data,'INSTALLED')
        request(b'list1','-')
        game()
        print('PASS tampering, truncation, install, replacement and play',flush=True)
    # Simulate damage to the newer bank. Preserve the older signed copy.
    subprocess.run(['mcopy','-o','-i',disk,'-','::/PCT00A.DAT'],input=b'bad',check=True)
    with boot(disk):
        ready()
        request(b'list0','org.pinstant.tidepool')
        game()
        print('PASS cold start, fallback and relaunch',flush=True)
    # Restore the corrupted file to a recognizable, but incomplete bank.
    subprocess.run(['mcopy','-o','-i',disk,'-','::/PCT00A.DAT'],input=bytes(32)+b'PCB2',check=True)
    with boot(disk):
        ready()
        request(b'-org.pinstant.tidepool','REMOVED')
        request(b'reload','RELOADED')
        request(b'list0','-')
        print('PASS removal and rescan',flush=True)
        snake=(root/'out/signed/snake.pcart').read_bytes()
        request(snake,'INSTALLED')
        game('org.pinstant.snake.cart')
        game('org.pinstant.snake.cart')
        print('PASS engine 1.3 writable game launch and relaunch',flush=True)
        for file,name in [('prism','prism'),('snake-pgl','snake.cart')]:
            request((root/f'out/signed/{file}.pcart').read_bytes(),'INSTALLED')
            game('org.pinstant.'+name,True)
        request(snake,'OLDER_VERSION')
        request(data,'INSTALLED')
        game()
        print('PASS PGL triangle and sprite carts, downgrade rejection and surface return',flush=True)
        if os.getenv('PIN_LARGE_CART'):
            large=Path(os.environ['PIN_LARGE_CART']).read_bytes()
            assert 32768<len(large)<=int(request(b'limit'))
            damaged=bytearray(large)
            damaged[1000000]^=1
            request(bytes(damaged),'BAD_CART')
            request(large,'INSTALLED')
            game('org.pinstant.large')
            print('PASS large signed cart, tamper rejection and named asset',flush=True)
            # Leave a slot for the real large game plus the legacy samples.
            if os.getenv('PIN_MIGRATION') and len(list(Path(os.environ['PIN_MIGRATION']).glob('*.pcart')))>=3:
                request(b'-org.pinstant.large','REMOVED')
        if os.getenv('PIN_MIGRATION'):
            for path in sorted(Path(os.environ['PIN_MIGRATION']).glob('*.pcart')):
                game_id=path.stem.rsplit('-',1)[0]
                request(path.read_bytes(),'INSTALLED')
                game(game_id,game_id in ('org.pinstant.snake','org.pinstant.matchimatchi'))
                print('PASS signed Store cart',game_id,flush=True)
        if os.getenv('PIN_TEST_ENGINE2'):
            for name,version in [('dusk-run',2),('starfall',2),('tidepool',4),('prism',3),('snake.cart',5)]:
                path=root/f'out/engine2/org.pinstant.{name}-{version}.pcart'
                request(path.read_bytes(),'INSTALLED')
                game('org.pinstant.'+name,name in ('prism','snake.cart'))
            request(data,'OLDER_VERSION')
            print('PASS Engine 2.0 migration and legacy downgrade rejection',flush=True)
    if os.getenv('PIN_TEST_ENGINE2'):
        owner=hashlib.sha256(b'org.pinstant.snake.cart\0snake.dat').digest()
        prefix=owner.hex()[:9].upper()
        for count,side in enumerate('AB',1):
            with boot(disk,monitor=True) as vm:
                ready()
                if os.getenv('PIN_MIGRATION') and (Path(os.environ['PIN_MIGRATION'])/'org.pinstant.matchimatchi-4.pcart').exists():
                    game('org.pinstant.matchimatchi',True)
                elif os.getenv('PIN_LARGE_CART'):
                    game('org.pinstant.large')
                game('org.pinstant.snake.cart',True,vm.stdin)
            path=f'::/S{prefix[:7]}.{prefix[7:]}{side}'
            data=subprocess.check_output(['mtype','-i',disk,path])
            assert len(data)==4176 and hashlib.sha256(data[32:]).digest()==data[:32]
            assert data[48:80]==owner and data[32:36]==b'PSV1'
            assert struct.unpack_from('<III',data,36)==(count,12,0)
            assert struct.unpack_from('<I',data,88)[0]==count
        print('PASS Snake rounds survive cold boot and alternate save banks',flush=True)
