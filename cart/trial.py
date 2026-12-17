"""Control the RAM-only native cart library over paired PC64 LAN or PS101 USB."""
import argparse
from pathlib import Path
import hashlib
import os
import sys
import time

ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'out/cart'
sys.path[:0]=[str(ROOT/'sdk/tools/pinctl'),str(ROOT/'kernel/ps101')]
import pc64

GAMES=('home','dusk','star')


class PC:
    def __init__(self,host):
        keypath=Path(os.getenv('PINCTL_PC_KEY') or Path.home()/'.config/pinstant/pc64.key')
        self.key=keypath.read_bytes()
        if len(self.key)!=32:
            raise ValueError('Invalid PC pairing key')
        self.addr=(host or os.getenv('PINCTL_PC_HOST') or pc64.discover(self.key),pc64.PORT)
        self.expected=None

    def command(self,op,data=None):
        return pc64.exchange(self.addr,self.key,op,data,expected=self.expected,timeout=8)

    def start(self):
        data=pc64.read_image(OUT/'efi/EFI/PINSTANT/BASE.EFI')
        target=hashlib.sha256(data).digest()
        state=self.command(pc64.STATUS)
        if state['trial'] and state['hash']!=target.hex():
            raise ValueError('Another PC trial is active. Exit it before starting the library.')
        if not state['trial']:
            self.command(pc64.TRIAL,data)
            pc64.wait_for(self.addr,self.key,True,target)
        self.expected=target

    def state(self):
        state=self.command(pc64.STATUS)
        if not state['trial'] or 'library' not in state:
            raise ValueError('No active PC library trial')
        self.expected=bytes.fromhex(state['hash'])
        return state['library']

    def upload(self,data):
        self.command(pc64.CART_PUT,data)

    def select(self,index):
        self.command(pc64.CART_HOME+index)

    def close(self):
        self.command(pc64.REVERT)
        pc64.wait_for(self.addr,self.key,False)


class Handheld:
    def __init__(self):
        import serial
        import send
        self.device=serial.Serial(send.port(),115200,timeout=1,write_timeout=6)

    def command(self,data):
        self.device.write(data)
        return self.device.readline().strip()

    def start(self):
        import send
        send.transfer(self.device,OUT/'library.pin',False)
        if self.command(b'!')!=b'RUN' or self.device.readline().strip()!=b'CART LIBRARY':
            raise ValueError('Library startup failed')

    def state(self):
        s=self.command(b'?\0\0\0')
        if not s.startswith(b'LIB '):
            raise ValueError('No active PS101 library trial')
        return int(s[4:],16)

    def upload(self,data):
        if len(data)>16384 or self.command(b'PC'+len(data).to_bytes(2,'little'))!=b'SEND':
            raise ValueError('PS101 is not ready for a cart')
        result=self.command(data)
        if result!=b'LOADED':
            raise ValueError(f'PS101 upload result {result!r}')

    def select(self,index):
        if self.command(b'SEL'+bytes([index]))!=b'SELECTED':
            raise ValueError('Select failed')

    def close(self):
        if self.command(b'U01!')!=b'CART END' or self.device.readline().strip()!=b'RETURN':
            raise ValueError('Missing U01 return')


def report(s):
    print(f'loaded={s&3} tested={(s>>2)&3} screen={GAMES[(s>>4)&3]} launches={s>>8}',flush=True)


def select(device,index):
    before=device.state()
    device.select(index)
    for _ in range(40):
        time.sleep(.1)
        s=device.state()
        if (s>>4)&3==index and (not index or ((s>>(index+1))&1 and
                ((before>>4)&3==index or s>>8!=before>>8))):
            report(s)
            return
    raise RuntimeError('No verified selection')


def exercise(device):
    select(device,0)
    for i,name in enumerate(GAMES[1:]):
        data=(OUT/(name+'.pcart')).read_bytes()
        if device.state()==0 and i==0:
            try:
                device.upload(data[:-1]+bytes([data[-1]^1]))
            except ValueError as err:
                if 'REJECTED' not in str(err) or device.state()!=0:raise
                print('Modified cart rejected')
            else:raise RuntimeError('Modified cart accepted')
        device.upload(data)
        if not device.state() & (1<<i):raise RuntimeError('No verified upload')
        print('Loaded',name,hashlib.sha256(data).hexdigest())
    for i in (1,2,0,1,0):select(device,i)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('platform',choices=('ps101','pc64'))
    parser.add_argument('action',choices=('start','test','status','exit',*GAMES))
    parser.add_argument('--host')
    args=parser.parse_args()
    device=PC(args.host) if args.platform=='pc64' else Handheld()
    if args.action=='start':device.start()
    report(device.state())
    if args.action in ('start','test'):exercise(device)
    elif args.action=='exit':device.close()
    elif args.action in GAMES:select(device,GAMES.index(args.action))


if __name__=='__main__':
    main()
