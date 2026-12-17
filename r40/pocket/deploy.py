"""Write only changed, verified blocks inside the 8GB test card's boot slot."""
from image import *
import os,subprocess,re,time
from serial.tools.list_ports import comports
assert sys.flags.optimize==0
kind=sys.argv[1]
assert kind in ('probe','smoke','bench','pocket','baseline','stock')
os.chdir(root)
sys.path.insert(0,'port')
sys.argv=['console','']
from console import cmd,s,put
def sha(b):return hashlib.sha256(b).hexdigest()
def remote(cmdline):
    v=cmd(cmdline)
    return v.strip().splitlines()[-1] if v.strip() else ''
def remotehash():
    return remote('dd if=/dev/mmcblk0 bs=4096 skip=21504 count=4096 2>/dev/null|sha256sum').split()[0]
def readcard():
    assert remote('cat /sys/class/block/mmcblk0/size')=='15728640'
    assert remote('cat /sys/class/block/mmcblk0p1/start')=='262144'
    assert remote('cat /proc/device-tree/model; echo').rstrip('\0')=='GA36-MB A33'
    assert remote('cat /sys/class/power_supply/axp20x-battery/status') in ('Charging','Full')
    assert remote('pidof puppy').isdigit()
    assert remote('cat /sys/class/udc/*/state')=='configured'
    return remotehash()
def full(b):
    assert len(b)<len(stock)
    return b+stock[len(b):]
with open('goodluckOS/R40-Gecko-panel1.img','rb') as f:
    f.seek(84<<20);stock=f.read(16<<20)
initial=full(Path('native/first-boot/test.boot').read_bytes())
assert sha(initial)=='9983477d047dd8ee60a77cccab6a02984333c982801b019ed71acdf8d5bb64ca'
old=readcard()
history=out/'verified'
history.mkdir(exist_ok=True)
if old==sha(initial):prev=initial
elif old==sha(stock):prev=stock
else:prev=full((history/(old+'.boot')).read_bytes())
assert sha(prev)==old
if kind=='baseline':nxt=initial
elif kind=='stock':nxt=stock
else:
    data=(out/(kind+'.boot')).read_bytes()
    subprocess.run([sys.executable,'kernel/r40/pocket/test.py',kind],check=True)
    assert data==(out/(kind+'.boot')).read_bytes()
    nxt=full(data)
    (history/(sha(nxt)+'.boot')).write_bytes(data)
if old!=sha(nxt):
    spans=[]
    for a in range(0,len(nxt),4096):
        if nxt[a:a+4096]!=prev[a:a+4096]:
            if spans and a-spans[-1][1]<=32768:spans[-1][1]=a+4096
            else:spans.append([a,a+4096])
    assert len(spans)<12
    print('Updating blocks',spans,flush=True)
    lines=['#!/bin/sh','set -e','cd /tmp']
    for j,(a,b) in enumerate(spans):
        putdata=out/'chunk'
        putdata.write_bytes(nxt[a:b])
        name='r40-pocket-%d'%j
        put(str(putdata),'/tmp/'+name)
        lines.append('echo "%s  %s" | sha256sum -c -'%(sha(nxt[a:b]),name))
    putdata.unlink()
    lines.append('check() { dd if=/dev/mmcblk0 bs=4096 skip=21504 count=4096 2>/dev/null | sha256sum | cut -d" " -f1; }')
    lines.append('[ "$(check)" = '+old+' ]')
    for j in reversed(range(len(spans))):
        lines.append('dd if=r40-pocket-%d of=/dev/mmcblk0 bs=4096 seek=%d conv=notrunc && sync'%(j,21504+spans[j][0]//4096))
    lines+=['[ "$(check)" = '+sha(nxt)+' ]','echo Verified']
    (out/'apply.sh').write_text('\n'.join(lines)+'\n')
    put(str(out/'apply.sh'),'/tmp/r40-pocket-apply')
    assert readcard()==old
    print(cmd('sh /tmp/r40-pocket-apply'))
    assert remotehash()==sha(nxt)
print('Verified',sha(nxt),flush=True)
s.write(b'sync; /sbin/reboot\r')
time.sleep(.3);s.close()
for i in range(100):
    if not any(p.product=='GA36MB' for p in comports()):break
    time.sleep(.2)
else:raise RuntimeError('No disconnect')
for i in range(300):
    if any(p.product=='GA36MB' for p in comports()):break
    time.sleep(1)
else:raise RuntimeError('No USB return')
time.sleep(3)
print('USB returned')
