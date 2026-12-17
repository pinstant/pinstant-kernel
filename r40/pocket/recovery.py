"""Make a self-contained, card-specific macOS rollback and reinstall kit."""
from image import *
import zipfile
dest=root/'native/Pocket-recovery'
dest.mkdir(exist_ok=True)
def digest(data):return hashlib.sha256(data).hexdigest()
with (root/'goodluckOS/R40-Gecko-panel1.img').open('rb') as f:
    f.seek(84<<20);stock=f.read(16<<20)
assert len(stock)==16<<20
def expand(p):
    b=p.read_bytes()
    assert 0<len(b)<=len(stock)
    return b+stock[len(b):]
baseline=expand(root/'native/first-boot/test.boot')
assert digest(baseline)=='9983477d047dd8ee60a77cccab6a02984333c982801b019ed71acdf8d5bb64ca'
pocket=expand(out/'pocket.boot')
allowed={digest(stock),digest(pocket),digest(baseline)}
for path in (out/'verified').glob('*.boot'):
    assert digest(expand(path))==path.stem
    allowed.add(path.stem)
template=(root/'native/first-boot/boot-region.command').read_text()
selection=template[template.index('card=$(python3'):template.index('readboot(){')]
for name,blob in [('goodluck',stock),('pocket',pocket)]:
    (dest/(name+'.boot')).write_bytes(blob)
    script=dest/('Restore-goodluckOS.command' if name=='goodluck' else 'Install-Pocket.command')
    script.write_text('''#!/bin/zsh
set -eu
set -o pipefail
cd "${0:A:h}"
export PYTHONOPTIMIZE=0
umask 077
'''+f'''target={name}.boot
expected={digest(blob)}
echo "$expected  $target" | shasum -a 256 -c -
'''+selection+'''readboot(){
 sudo /bin/dd if="$device" bs=4096 skip=21504 count=4096 2>/dev/null
}
old=$(readboot | shasum -a 256 | cut -d' ' -f1)
case "$old" in
  '''+'|'.join(sorted(allowed))+''') ;;
  *) echo "Unknown boot region. Stopped without writing."; exit 1 ;;
esac
if [[ "$old" != "$expected" ]];then
 echo "Installing $target in the verified boot slot."
 sudo /bin/dd if="$target" of="$device" bs=4096 seek=21504 count=4096 conv=notrunc
 sync
 diskutil unmountDisk "$card"
fi
readboot | cmp - "$target"
echo "Boot slot verified."
diskutil eject "$card"
''')
    script.chmod(0o755)
(dest/'README.txt').write_text("""For the project owner's 8 GB 1081CS0 card only. Use a Mac with Python 3.
Power down the R40, put the card in the Mac reader and double-click Restore-goodluckOS.command.
Install-Pocket.command reinstalls the interactive native build. Both require the Mac password.
The scripts check the media, partition sizes and known SHA-256 before writing the 16 MiB slot
at 84 MiB. They verify and eject. Leave the card connected until verification finishes.
They cannot repair an unrecognised or partially overwritten slot. They preserve the files on HOME,
including the Linux app and test cartridge. This kit is not a full card backup.
""")
with zipfile.ZipFile(root/'native/R40-Pocket-recovery.zip','w',zipfile.ZIP_DEFLATED) as z:
    for p in sorted(dest.iterdir()):
        if p.suffix in ('.boot','.command','.txt'):z.write(p,'Pocket-recovery/'+p.name)
print('Pocket',digest(pocket),'goodluckOS',digest(stock))
