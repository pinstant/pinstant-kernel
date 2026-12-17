"""Upgrade the PS101 bench card through U01 with a matching local build."""
from pathlib import Path
import argparse, hashlib, serial, struct, subprocess, sys, zlib
from send import port
from update import OUT, ROOT, packet, transfer, validate

def request(helper, op=0, image=b''):
    with serial.Serial(port(),115200,timeout=15,write_timeout=20) as s:
        result=transfer(s,packet(helper,op,0,0x55aeec9c,image))
        if result[-1]!='RETURN':
            raise IOError('Missing monitor return')
        return result

def restart(helper,target):
    with serial.Serial(port(),115200,timeout=15,write_timeout=20) as s:
        result=transfer(s,packet(helper,2,0,target),reboot=True)
    if 'BOOT PAIR VERIFIED' not in result or result[-1]!='REBOOTING':
        raise IOError('Missing reboot confirmation')

def boot_pair():
    starter=(OUT/'fast.pin').read_bytes()
    core=(OUT/'quake.bin').read_bytes()
    target=validate(starter)
    if struct.unpack_from('<4sII',starter,72)!=(b'PFS1',zlib.crc32(core),len(core)):
        raise ValueError('Mismatched starter and dashboard')
    return target,starter+core

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    modes=parser.add_mutually_exclusive_group()
    modes.add_argument('--install',action='store_true',help='Stage, verify, install and restart.')
    modes.add_argument('--restart',action='store_true',help='Recheck installed kernel and SD02 backup and restart.')
    modes.add_argument('--kernel-from',type=Path,metavar='CURRENT',
                       help='Replace just the kernel if CURRENT matches the installed CRC and restart.')
    args=parser.parse_args()
    helper=(OUT/'card-install.bin').read_bytes()
    if args.restart:
        restart(helper,boot_pair()[0])
        return
    if args.kernel_from:
        old=validate(args.kernel_from.read_bytes())
        target,image=boot_pair()
        if old==target:raise ValueError('Same kernel')
        print(f'Kernel only {old:08X} -> {target:08X}',flush=True)
        with serial.Serial(port(),115200,timeout=15,write_timeout=20) as s:
            result=transfer(s,packet(helper,3,0,old,image),reboot=True)
        expected={'ENGINE VERIFIED','PAK SIZE VERIFIED','CORE VERIFIED','STAGE VERIFIED',
                  f'PREVIOUS {old:08X}',f'INSTALLED {target:08X}','UPDATE VERIFIED'}
        if not expected.issubset(result) or result[-1]!='REBOOTING':
            raise IOError('Missing kernel or reboot confirmation')
        return
    probe=request(helper)
    required={'PROBE OK','VOLUME 00000000','SECTORS 00EFFF20'}
    if args.install:
        required.update({'CURRENT 55AEEC9C','BACKUP DB98DB08'})
    if not required.issubset(probe):
        raise IOError('Unexpected card or boot files')
    if not args.install:return
    target,image=boot_pair()
    for name,src in [('PINSTANT.BIN','fast.pin'),('GLQUAKE.ARM','glquake.arm'),
                     (f"{zlib.crc32((OUT/'quake.bin').read_bytes()):08X}.KRN",'quake.bin')]:
        if (ROOT/'build/ps101'/name).read_bytes()!=(OUT/src).read_bytes():
            raise IOError('Firmware and engine must be from one profile build')
    pak=(OUT/'PAK0.PAK').read_bytes()
    if hashlib.md5(pak).hexdigest()!='5906e5998fc3d896ddaf5e6a62e03abb' or zlib.crc32(pak)!=0x74e3b084:
        raise IOError('Expected shareware 1.06')
    print(f'TARGET {target:08X}',flush=True)
    subprocess.run([sys.executable,'-Bu',ROOT/'handheld/ram.py','--stage-only'],check=True)
    result=request(helper,1,image)
    expected={'RAM ASSETS VERIFIED','ENGINE VERIFIED','PAK VERIFIED','CORE VERIFIED','STAGE VERIFIED',
              'PREVIOUS 55AEEC9C',f'INSTALLED {target:08X}','UPDATE VERIFIED'}
    if not expected.issubset(result):
        raise IOError('Missing readback confirmation')
    print('Boot pair and game verified. Previous starter is PINBACK.BIN.')
    restart(helper,target)

if __name__=='__main__':main()
