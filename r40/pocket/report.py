from image import *
import base64,os
os.chdir(root)
sys.path.insert(0,'port')
sys.argv=['console','']
from console import cmd,s
print(cmd('uptime; pidof puppy; cat /sys/class/power_supply/*/capacity'))
d=base64.b64decode(cmd('base64 /proc/device-tree/pinstant,report'))
assert len(d)==512,len(d)
r=struct.unpack('<128I',d)
print([(i,hex(x)) for i,x in enumerate(r) if x])
s.write(b'exit\r')
