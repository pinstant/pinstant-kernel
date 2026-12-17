"""PS101 Wi-Fi setup over trusted USB. No passwords in files or arguments."""
import argparse
import http.client
import getpass
import hashlib
import ipaddress
import json
from pathlib import Path
import sys
from serial.tools.list_ports import comports
import secrets
import serial
import struct
import time
import zlib
from send import port
from update import OUT, HEADER, MAGIC, transfer


def config(name, password, token):
    ssid=name.encode('utf-8')
    if not 1<=len(ssid)<=32 or not 8<=len(password)<=63:
        raise ValueError('Expected an SSID and a WPA2 Personal passphrase')
    pmk=hashlib.pbkdf2_hmac('sha1',password,ssid,4096,32)
    # Stable private station address for this board and network.
    mac=b'\x02'+hashlib.sha256(b'PS101 MT6592'+ssid).digest()[:5]
    return struct.pack('<32sB6sx32s32s32s',ssid,len(ssid),mac,pmk,secrets.token_bytes(32),
                       hashlib.sha256(token.encode('ascii')).digest())


def probe(provision):
    image=(OUT/'profile.bin').read_bytes()
    if not 64<=len(image)<0x40000:raise ValueError('Bad probe size')
    raw=image.ljust(0x40000,b'\0')+provision
    packet=HEADER.pack(MAGIC,len(raw),zlib.crc32(raw),0x81000000,1)+raw
    with serial.Serial(port(),115200,timeout=8,write_timeout=10) as device:
        result=transfer(device,packet)
    if 'RETURN' not in result:raise RuntimeError('Missing U01 return')


def dashboard():
    ports=[p.device for p in comports() if (p.vid,p.pid)==(0x1209,1) and
           (p.serial_number or '').upper() in ('PS101SD1','PS101U01')]
    if len(ports)!=1:raise SystemExit('Connect exactly one PS101 running Home')
    return serial.Serial(ports[0],115200,timeout=.35,write_timeout=3)


def crc16(data):
    crc=0
    for b in data:
        crc^=b
        for _ in range(8):
            crc=(crc>>1)^(0xa001 if crc&1 else 0)
    return crc


def receive(device,prefix,timeout):
    end=time.monotonic()+timeout
    while time.monotonic()<end:
        line=device.readline().decode('ascii',errors='replace').strip()
        if not line:continue
        print(line,flush=True)
        if line.startswith(prefix):return line
        if line in ('WIFI OFF','CONFIG ERROR'):break
    raise RuntimeError('No '+prefix+' confirmation')


def join(provision):
    with dashboard() as device:
        device.reset_input_buffer()
        device.write(b'?\0\0\0')
        receive(device,'DASH ',4)
        device.write(b'W\xfe\0\0')
        receive(device,'WIFI CONFIG',3)
        payload=b''.join(b'W'+bytes([i//2])+provision[i:i+2] for i in range(0,len(provision),2))
        device.write(payload+struct.pack('<BBH',87,255,crc16(provision)))
        line=receive(device,'IP ',48)
        return str(ipaddress.IPv4Address(line[3:]))


def pair(ip,mac,token):
    sys.path.insert(0,str(Path(__file__).resolve().parents[2]/'sdk/tools/pinctl'))
    import pinctl
    for _ in range(5):
        hello=pinctl.hello(ip,timeout=3)
        if hello:break
        time.sleep(1)
    if not hello or hello.get('console')!=mac or hello.get('model')!='PS101':
        raise RuntimeError('PS101 did not identify itself on the LAN')
    c=pinctl.Console(ip,token,timeout=5)
    st=c.json('GET','/v1/status')
    print(pinctl.status_summary(st))
    path=Path(pinctl.cfg_path())
    settings=json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
    settings.setdefault('consoles',{})[mac]={'token':token,'id':'ps101-usb','last_ip':ip}
    pinctl.cfg_save(settings)
    print('Paired for this session. Run pinctl --host',ip,'status')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ssid',nargs='?')
    parser.add_argument('--disconnect',action='store_true')
    parser.add_argument('--probe',action='store_true',help='Test a RAM station build and return to U01')
    parser.add_argument('--repeat',action='store_true',help='Keep credentials in this local process between tests')
    args=parser.parse_args()
    if args.disconnect:
        with dashboard() as device:
            device.write(b'W\xfc\0\0')
            receive(device,'WIFI OFF',4)
        return
    if not args.ssid:parser.error('SSID required')
    # Never let getpass fall back to echoing a credential in a redirected shell.
    if not sys.stdin.isatty():
        raise SystemExit('Run in an interactive terminal for the hidden password prompt')
    pw=getpass.getpass('Wi-Fi passphrase: ').encode('utf-8')
    while True:
        token=secrets.token_hex(32)
        cfg=config(args.ssid,pw,token)
        try:
            if args.probe:probe(cfg)
            else:pair(join(cfg),cfg[33:39].hex(),token)
        except (RuntimeError, ValueError, OSError, http.client.HTTPException) as exc:
            if not args.repeat:raise SystemExit(str(exc))
            print(exc)
        if not args.repeat or input('Enter to re-test, q to exit: '):break


if __name__=='__main__':main()
