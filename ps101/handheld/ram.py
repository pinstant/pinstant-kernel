"""Transfer an existing local PAK into PS101 RAM through the U01 monitor."""
import argparse,hashlib,struct,zlib,sys,time
from pathlib import Path
import serial
root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root))
from send import port
from update import transfer,validate
parser=argparse.ArgumentParser()
parser.add_argument('--pak',type=Path,default=root/'out/PAK0.PAK')
parser.add_argument('--stage-only',action='store_true')
parser.add_argument('--cached',action='store_true')
args=parser.parse_args()
pak=args.pak.read_bytes()
if hashlib.md5(pak).hexdigest()!='5906e5998fc3d896ddaf5e6a62e03abb':raise SystemExit('Expected the local shareware 1.06 PAK')
out=root/'out'
with serial.Serial(port(),115200,timeout=12,write_timeout=15) as s:
    # The probe re-arms the one-shot RAM boot marker even on a cache hit.
    started=time.monotonic()
    helper=(out/'stage.bin').read_bytes()
    if not 64<=len(helper)<65536:raise ValueError("Invalid stage helper")
    probe=helper.ljust(65536,b'\0')+b'\xff'*5
    check=struct.pack('<8s4I',b'PS101ARM',len(probe),zlib.crc32(probe),0x81000000,1)+probe
    if 'PAK PRESENT' not in transfer(s,check):
        if args.cached:raise SystemExit('PAK not cached. Retry without --cached.')
        start=0
        while start<len(pak):
            end=min(len(pak),start+(1048576 if start else 32768))
            payload=helper.ljust(65536,b'\0')+struct.pack('<I',start)+pak[start:end]
            raw=struct.pack('<8s4I',b'PS101ARM',len(payload),zlib.crc32(payload),0x81000000,1)+payload
            if 'PAK CHUNK OK' not in transfer(s,raw):raise RuntimeError('Chunk failed')
            start=end
            print(start,'bytes',round(time.monotonic()-started,1),'s',flush=True)
    helper=(out/'stage.bin').read_bytes()
    provider=helper.ljust(65536,b'\0')+struct.pack('<I',0xfffffffe)+(out/'glquake.arm').read_bytes()
    raw=struct.pack('<8s4I',b'PS101ARM',len(provider),zlib.crc32(provider),0x81000000,1)+provider
    if 'ENGINE OK' not in transfer(s,raw):raise RuntimeError('GLQuake provider failed')
    if args.stage_only:sys.exit()
    data=(out/'quake.pin').read_bytes()
    validate(data)
    s.reset_input_buffer()
    def expect(t):
        line=s.readline().strip()
        if line!=t:raise RuntimeError(line)
    s.write(b'?');expect(b'PINSTANT U01')
    s.write(data[:24]);expect(b'SEND')
    for i in range(24,len(data),4096):
        part=data[i:i+4096]
        if s.write(part)!=len(part):raise IOError('Incomplete kernel transfer')
    expect(b'VERIFIED')
    s.write(b'!');expect(b'RUN')
    until=time.monotonic()+90
    while time.monotonic()<until:
        msg=s.readline().decode(errors='replace').strip()
        if not msg:continue
        print(msg,flush=True)
        if msg=='PLAYING' or msg.startswith('DASH focus='):break
        if msg.startswith('ERROR'):raise SystemExit(msg)
    else:raise SystemExit('No frame confirmation. Check the PS101 screen.')
