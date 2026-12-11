"""Host test and fuzz of the consumer / system-control key parser (src/kernel/hidkeys.c).
Built with the address and undefined-behaviour sanitizers: the parser reads device-supplied data."""
from pathlib import Path
import os, subprocess, sys
root = Path(__file__).resolve().parents[2]
out = root / 'build'; out.mkdir(exist_ok=True)
exe = out / ('hidkeys_test.exe' if os.name == 'nt' else 'hidkeys_test')
src = ['test/hidkeys_host/test_hidkeys.c', 'src/kernel/hidkeys.c', 'src/kernel/hidrep.c']
san = [] if os.environ.get('NO_SANITIZE') else ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
subprocess.run([os.environ.get('CC', 'clang'), '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-DHOST', *san, *[str(root / s) for s in src], '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)]).returncode)
