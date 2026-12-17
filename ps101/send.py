"""Send a trusted Pinstant development image to the local U01 COM port."""
import argparse,struct,zlib,time
from pathlib import Path
import serial
from serial.tools.list_ports import comports

def port():
    found=[p.device for p in comports() if (p.vid,p.pid)==(0x1209,1) and
           (p.serial_number or '').upper().startswith('PS101U01')]
    if len(found)!=1: raise SystemExit('Expected one PS101U01 test device, found '+str(len(found)))
    return found[0]

def transfer(s,path=None,execute=False):
    def expect(tag):
        line=s.readline().strip()
        print(line.decode('ascii','replace'),flush=True)
        if line!=tag: raise RuntimeError('Expected '+repr(tag))
    s.reset_input_buffer()
    s.write(b'?')
    expect(b'PINSTANT U01')
    if not path: return
    data=path.read_bytes()
    magic,n,crc,addr,v=struct.unpack_from('<8s4I',data)
    if (magic!=b'PS101ARM' or v!=1 or not 64<=n<=8388608 or len(data)!=24+n or
        addr not in (0x84000000,0x81000000) or zlib.crc32(data[24:])!=crc):
        raise ValueError('Invalid package')
    s.write(data[:24])
    expect(b'SEND')
    for start in range(24,len(data),4096):
        chunk=data[start:start+4096]
        if s.write(chunk)!=len(chunk): raise IOError('Short write')
    expect(b'VERIFIED')
    if execute:
        s.write(b'!')
        expect(b'RUN')
        end=time.monotonic()+60
        while time.monotonic()<end:
            line=s.readline().strip()
            if line: print(line.decode('ascii','replace'),flush=True)
            if line==b'RETURN': return
            if line==b'JUMP' and path.name.lower()=='sdtest.pin':
                print('Handoff requested. Check the handheld for SD01 and a changing LIVE counter.')
                return
        raise TimeoutError('No return to monitor. A standalone kernel may still be running.')

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image',type=Path,nargs='?')
    parser.add_argument('--run',action='store_true')
    args=parser.parse_args()
    with serial.Serial(port(),115200,timeout=4,write_timeout=10) as s:
        transfer(s,args.image,args.run)
