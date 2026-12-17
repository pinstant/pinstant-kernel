"""Exercise Home on SD or in a U01 RAM session with no keyboard bridge."""
import argparse
from pathlib import Path
import re
import sys
import time
import serial
from serial.tools.list_ports import comports

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from send import port


def smoke(s, from_sd=False):
    def query(command=b'?', pause=.35):
        s.write(command.ljust(4,b'\0'))
        time.sleep(pause)
        msg=s.read_all().decode('ascii','replace').strip()
        if msg:
            print(msg, flush=True)
        return msg

    def wait_for(pattern, timeout=10):
        deadline=time.monotonic()+timeout
        while time.monotonic()<deadline:
            m=re.search(pattern,query())
            if m:
                return m
        raise RuntimeError('Timed out waiting for '+pattern)

    def press(mask, hold=.3):
        try:
            return query(b'K'+mask.to_bytes(3,'little'),hold)
        finally:
            query(b'K',.18)

    if 'DASH ' not in query():
        raise SystemExit('Expected a running dashboard on Play')
    # Only counters and device diagnostics are exposed by the network panel.
    s.write(b'K\x00\x00\x10')
    time.sleep(.25)
    s.write(b'K\x00\x00\x00')
    try:
        # No further USB writes until the synchronous survey finishes.
        deadline=time.monotonic()+18
        while time.monotonic()<deadline:
            line=s.readline().decode('ascii','replace').strip()
            if line:
                print(line, flush=True)
            if re.search(r'WIFI done=1 networks=\d+',line):
                break
        else:
            raise RuntimeError('Survey did not complete')
    finally:
        press(32)
    wait_for('DASH ')
    if not from_sd:
        query(b'G\x01')
    launch=time.monotonic()
    press(16,.7)
    wait_for(r'MALI 1 GPU [1-9]\d* TRI [1-9]\d* KiB \d+ ERR 0',timeout=55 if from_sd else 10)
    print(f'Play to Mali confirmation {time.monotonic()-launch:.1f}s',flush=True)
    pos=r'PLAYER (-?\d+) (-?\d+)'
    start=wait_for(pos).groups()
    press(1,.45)
    end=wait_for(pos).groups()
    if start==end:
        raise RuntimeError('E1M1 player did not move')
    press(2,.62)
    back=wait_for(pos).groups()
    if int(back[1])>=int(end[1]):
        raise RuntimeError('Down failed to move the player back')
    wait_for(r'MALI 1 GPU [1-9]\d* TRI [1-9]\d* KiB \d+ ERR 0')
    press(0x300)
    wait_for('DASH ')
    print('PASS Wi-Fi survey, Mali rendering, forward and back, return to Home')


def dashboard_port(wait_sd):
    started=time.monotonic()
    while True:
        sd=[p.device for p in comports() if (p.vid,p.pid)==(0x1209,1) and
            (p.serial_number or '').upper()=='PS101SD1']
        if len(sd)>1:
            raise SystemExit('Multiple PS101 SD dashboards connected')
        if sd:
            print(f'PS101SD1 {sd[0]} detected after {time.monotonic()-started:.1f}s',flush=True)
            return sd[0],True
        if wait_sd is None:
            return port(),False
        if time.monotonic()-started>=wait_sd:
            raise SystemExit('Timed out waiting for PS101SD1')
        time.sleep(2)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wait-sd',type=int,metavar='SECONDS',
                        help='Require an SD boot and wait for the dashboard USB device')
    name,from_sd=dashboard_port(parser.parse_args().wait_sd)
    if from_sd:
        time.sleep(2)
    with serial.Serial(name,115200,timeout=.5,write_timeout=8) as device:
        device.reset_input_buffer()
        smoke(device,from_sd)
