"""Recheck saved device telemetry against each matching ARM build."""
from image import *
import ast
from test import run

def read(name):
    lines=(out/(name+'-physical.txt')).read_text().splitlines()
    data=[0]*128
    for i,v in ast.literal_eval(lines[-1]):data[i]=int(v,16)
    assert data[0]==0x50494e32 and data[32]==2 and data[35]==2 and data[42]==33
    assert not any(data[124:]) and not data[56] and not data[39]
    return data

for kind,name in [('bench','all-bench'),('pocket','all-pocket')]:
    data=read(name)
    expected=run(kind,'installed')
    assert list(expected[90:94])==data[90:94],data[90:94]
    assert data[58]==0xccdf6042 and expected[55]==data[55]
    if kind=='bench':
        assert data[44]==1 and data[46:49]==[60,0x7aacf137,1]
        assert data[94:96]==[12,4095] and data[108:114]==[2,3,9,511,7,127] and data[121:123]==[2,3]
        print('GB range %.1f–%.1f fps'%(360*24000000/max(data[96:108]),360*24000000/min(data[96:108])))
        assert data[57]==2 and not any(data[59:68]) and not data[81]
        assert data[93]==1 and data[83]==14 and data[85:87]==[4,16]
        print('NES %.2f fps, Snake launch and 14 frames %.3f seconds'%(60*24000000/data[45],data[84]/24000000))
    else:
        assert data[90]==2
        assert 144000000 <= (data[15]-data[5])%2**32 < 240000000
    print('PASS',kind,'sample checksum %08x'%data[58],'second frame %.2f ms'%(data[54]/24000))
