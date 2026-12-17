"""Boot the test cart on an isolated temporary EFI disk with a disposable key."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/'kernel/uefi'))
from smoke_lan import boot, ADDR, pc64

with tempfile.TemporaryDirectory() as d:
    disk=Path(d)/'cart.img'
    with disk.open('wb') as f:
        f.truncate(80<<20)
    subprocess.run(['mkfs.fat','-F','32',disk],check=True)
    subprocess.run(['mcopy','-s','-i',disk,root/'out/cart/efi/EFI','::/'],check=True)
    key=os.urandom(32)
    subprocess.run(['mcopy','-i',disk,'-','::/EFI/PINSTANT/LAN.KEY'],input=key,check=True)
    expected=hashlib.sha256((root/'out/cart/efi/EFI/PINSTANT/BASE.EFI').read_bytes()).hexdigest()
    with boot(disk):
        for i in range(40):
            time.sleep(.6)
            try:
                status=pc64.exchange(ADDR,key,timeout=2)
            except (OSError,ConnectionError):
                continue
            if status['ready'] and status['hash']==expected:
                assert status['library']==0
                break
        else:
            raise RuntimeError('No verified EFI cart result')
        def send(op,data=None):
            return pc64.exchange(ADDR,key,op,image=data,timeout=5)
        def verify(bits):
            for _ in range(40):
                status=send(pc64.STATUS)
                assert status['hash']==expected
                if status['library']==bits:return
                time.sleep(.25)
            raise RuntimeError(f"Expected {bits:04x}, got {status['library']:04x}")
        first,second=[(root/'out/cart'/n).read_bytes() for n in ('dusk.pcart','star.pcart')]
        try:
            send(pc64.CART_PUT,first[:-1]+bytes([first[-1]^1]))
        except ValueError as exc:
            assert 'REJECTED' in str(exc)
        else:raise AssertionError('modified cart accepted')
        verify(0)
        send(pc64.CART_PUT,first)
        send(pc64.CART_PUT,second)
        verify(3)
        for op,bits in [(pc64.CART_FIRST,0x117),(pc64.CART_SECOND,0x22f),
                        (pc64.CART_HOME,0x20f),(pc64.CART_FIRST,0x31f),
                        (pc64.CART_HOME,0x30f)]:
            send(op)
            verify(bits)
        print('PASS empty library, rejected modification, both carts, switching, relaunch and return')
