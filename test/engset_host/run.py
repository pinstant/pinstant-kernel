"""Host test of engine settings (engset.c): the manifest's "settings", the values file, the getter."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('engset_test.exe' if os.name == 'nt' else 'engset_test')
src = ['test/engset_host/test_engset.c', 'src/kernel/engset.c', 'src/lib/json.c']
subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST', *[str(root / s) for s in src], '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
