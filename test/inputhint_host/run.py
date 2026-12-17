"""Host test of HNT1 (inputhint.c): the controller used last, for control hints."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('inputhint_test.exe' if os.name == 'nt' else 'inputhint_test')
src = ['test/inputhint_host/test_inputhint.c', 'src/kernel/inputhint.c']
subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST', *[str(root / s) for s in src], '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
