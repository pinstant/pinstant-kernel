"""Host test of the keyboard Home keys: the Windows-key tap rule and the stored list."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('hometap_test.exe' if os.name == 'nt' else 'hometap_test')
src = ['test/hometap_host/test_hometap.c', 'src/kernel/hometap.c', 'src/kernel/os_settings.c', 'src/lib/json.c']
subprocess.run([os.environ.get('CC', 'clang'), '-O1', '-g', '-Wall', '-Wextra', '-DHOST', *[str(root / s) for s in src], '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
