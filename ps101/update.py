"""Package checks and RAM transport for the PS101 recovery monitor."""
import argparse,os,re,struct,subprocess,time,zlib
from pathlib import Path

ROOT=Path(__file__).resolve().parent
OUT=ROOT/'out'
MAGIC=b'PS101ARM'
HEADER=struct.Struct('<8s4I')
LIMIT=8*1024*1024
OFFSET=65536

def validate(data):
    if len(data)<88 or len(data)>LIMIT-OFFSET-16:
        raise ValueError('Package is too short or too large for U01')
    magic,n,crc,addr,version=HEADER.unpack_from(data)
    if (magic,n,addr,version)!=(MAGIC,len(data)-24,0x84000000,1) or zlib.crc32(data[24:])!=crc:
        raise ValueError('Expected a valid SD kernel for PS101 at 0x84000000')
    if struct.unpack_from('<3I',data,24+36)!=(0x016f2818,0,n):
        raise ValueError('Missing standalone kernel entry header. Use send.py for RAM tests.')
    return crc

def packet(helper,op=0,vol=0,old=0,data=b''):
    if not 64<=len(helper)<OFFSET: raise ValueError('Invalid helper size')
    plan=struct.pack('<4sIII',b'UP01',op,vol,old)+data
    body=helper.ljust(OFFSET,b'\0')+plan
    if len(body)>LIMIT: raise ValueError('Upload exceeds RAM limit')
    return HEADER.pack(MAGIC,len(body),zlib.crc32(body),0x81000000,1)+body

def transfer(s,data,reboot=False):
    def write(buf):
        if s.write(buf)!=len(buf): raise IOError('Incomplete serial write')
    def expect(text):
        got=s.readline().strip()
        if got!=text: raise IOError(f'Expected {text!r}, received {got!r}')
    s.reset_input_buffer()
    write(b'?')
    expect(b'PINSTANT U01')
    write(data[:24])
    expect(b'SEND')
    for p in range(24,len(data),4096): write(data[p:p+4096])
    expect(b'VERIFIED')
    write(b'!')
    expect(b'RUN')
    lines=[]
    deadline=time.monotonic()+120
    while time.monotonic()<deadline:
        raw=s.readline()
        if not raw: continue
        text=raw.decode('ascii','replace').strip()
        print(text,flush=True)
        lines.append(text)
        deadline=time.monotonic()+120
        if text=='RETURN' or (reboot and text=='REBOOTING'): break
    else:
        raise TimeoutError('No completion message. Check the handheld before retrying.')
    if 'UPDATE FAILED' in lines: raise IOError('Update stopped. Inspect the error above.')
    return lines
